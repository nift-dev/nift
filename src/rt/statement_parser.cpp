// Statement dispatch of the Runtime 2.0 script parser (see
// statement_parser.h). Comments name the legacy behaviour each rule
// reproduces.
#include "rt/statement_parser.h"

#include "rt/control_flow.h"

#include <algorithm>
#include <cctype>
#include <string>

namespace nift::rt::detail {

// The translator's boundary(): keyword followed by end of region or a
// character that is neither alphanumeric nor '_'.
bool StatementParser::boundary(std::uint32_t p, std::uint32_t end, std::string_view kw) const {
    if (p >= end || src_[p] != kw[0] || !starts(src_, p, end, kw)) return false;
    const std::uint32_t after = p + static_cast<std::uint32_t>(kw.size());
    return after == end || !is_ident_char(src_[after]);
}

Step StatementParser::fail(const char* message, std::uint32_t offset) {
    error_.message = message;
    error_.offset = offset;
    return Step::Error;
}

// A nested block is translated as part of the enclosing one, so errors in it
// keep the enclosing mode.
NodeId StatementParser::body_block(std::uint32_t open, std::uint32_t close, bool& ok) {
    std::vector<NodeId> children;
    ok = block(open + 1, close, children);
    const NodeId id = ast_.add(NodeKind::Block, open, close + 1);
    ast_.set_list(id, children);
    return id;
}

NodeId StatementParser::expression(std::uint32_t begin, std::uint32_t end, bool ternary_ok, bool condition) {
    OpaqueReason why = OpaqueReason::None;
    ExprOptions options;
    options.ternary_at_top = ternary_ok;
    options.condition = condition;
    const NodeId id = parse_expression_text(ast_, begin, end, options, why);
    if (id != kNoNode) return id;
    return make_opaque(ast_, begin, end, why == OpaqueReason::None ? OpaqueReason::LegacyRuntimeError : why);
}

bool StatementParser::block(std::uint32_t begin, std::uint32_t end, std::vector<NodeId>& out) {
    const DepthGuard guard(block_depth(), kMaxBlockDepth);
    if (guard.exceeded) {
        out.push_back(make_opaque(ast_, begin, end, OpaqueReason::NestingLimit));
        return true;
    }
    std::uint32_t i = begin;
    while (i < end) {
        i = skip_space(src_, i, end);
        if (i >= end) break;
        const std::uint32_t start = i;
        if (!may_start_keyword(src_[i])) {
            if (!general_stmt(i, end, out)) { error_.statement_begin = start; return false; }
            continue;
        }
        bool stop = false;
        Step step = fn_decl(i, end, out);
        if (step == Step::NoMatch) step = enum_decl(i, end, out);
        if (step == Step::NoMatch) step = struct_decl(i, end, out);
        if (step == Step::NoMatch) step = export_stmt(i, end, out);
        if (step == Step::NoMatch) step = import_stmt(i, end, out, stop);
        if (step == Step::NoMatch) step = comment(i, end);
        if (step == Step::NoMatch) step = while_stmt(i, end, out);
        if (step == Step::NoMatch) step = try_stmt(i, end, out);
        if (step == Step::NoMatch) step = for_stmt(i, end, out);
        if (step == Step::NoMatch) step = if_stmt(i, end, out);
        if (step == Step::NoMatch) step = return_stmt(i, end, out);
        if (step == Step::NoMatch) step = throw_stmt(i, end, out);
        if (step == Step::NoMatch) step = jump_stmt(i, end, out, "break", NodeKind::Break);
        if (step == Step::NoMatch) step = jump_stmt(i, end, out, "continue", NodeKind::Continue);
        if (step == Step::Error) { error_.statement_begin = start; return false; }
        if (stop) return true;
        if (step == Step::NoMatch && !general_stmt(i, end, out)) { error_.statement_begin = start; return false; }
    }
    return true;
}

// Any other statement: text up to ';' or newline at bracket depth 0 outside
// quotes. Depth may go negative, which suppresses splitting until it returns
// to zero, exactly as in the translator.
bool StatementParser::general_stmt(std::uint32_t& i, std::uint32_t end, std::vector<NodeId>& out) {
    const std::uint32_t start = i;
    StatementScan scan;
    i = statement_end(src_, i, end, &scan);
    const std::uint32_t stop = std::min(i, end);
    const std::string_view stmt = trim(src_.substr(start, stop - start));
    // feature-site-dx: the translator rejects a statement whose scan reaches
    // the end of its block inside a quote or an unclosed '[' (the rest of the
    // block would otherwise be swallowed). Same rule, opener and wording.
    const bool shebang = stmt.size() >= 2 && stmt[0] == '#' && stmt[1] == '!';
    const bool open_literal = scan.quoted || (scan.brackets > 0 && scan.first_bracket != kNoOffset);
    if (i >= end && !stmt.empty() && stmt[0] != '@' && stmt[0] != '$' && !shebang && open_literal) {
        const std::uint32_t opener = scan.quoted
            ? (scan.first_multiline_quote != kNoOffset ? scan.first_multiline_quote : scan.quote_open)
            : scan.first_bracket;
        std::uint32_t line = 1, line_start = 0;
        for (std::uint32_t k = 0; k < opener; ++k) if (src_[k] == '\n') { ++line; line_start = k + 1; }
        const std::string where = std::to_string(line) + ":" + std::to_string(opener - line_start + 1);
        if (scan.quoted)
            error_.message = "unterminated string literal opened at " + where + " (no closing " +
                             std::string(1, src_[opener]) + " on that line)";
        else
            error_.message = "unterminated array literal or index: '[' opened at " + where + " has no closing ']'";
        error_.offset = opener;
        return false;
    }
    if (shebang && i < end && src_[i] == ';') {
        // Legacy can execute the rest of a semicolon-delimited line. Keep
        // this spelling outside the plain comment contract.
        const NodeId id = ast_.add(NodeKind::TemplateStmt, start, i);
        ast_.at(id).a = make_opaque(ast_, start, i, OpaqueReason::TemplateText);
        out.push_back(id);
    } else if (!stmt.empty()) {
        out.push_back(classify_statement(start, start + static_cast<std::uint32_t>(stmt.size())));
    }
    if (i < end) ++i;
    return true;
}

// The translator's choice for a general statement: shebang comment,
// verbatim template text, `await` expression, external command, or `$[...]`.
NodeId StatementParser::classify_statement(std::uint32_t start, std::uint32_t stmt_end) {
    const std::string_view stmt = src_.substr(start, stmt_end - start);
    if (stmt.size() >= 2 && stmt[0] == '#' && stmt[1] == '!') {
        // The translator emits `@//` + statement: only its first line is a
        // comment, the rest runs as template text.
        if (stmt.find('\n') == std::string_view::npos) return ast_.add(NodeKind::Comment, start, stmt_end);
        const NodeId id = ast_.add(NodeKind::TemplateStmt, start, stmt_end);
        ast_.at(id).a = make_opaque(ast_, start, stmt_end, OpaqueReason::TemplateText);
        return id;
    }
    if (stmt[0] == '@' || stmt[0] == '$') {
        const NodeId declaration = template_declaration(start, stmt_end);
        if (declaration != kNoNode) return declaration;
    }
    if (stmt[0] == '@' || stmt[0] == '$') {
        const NodeId id = ast_.add(NodeKind::TemplateStmt, start, stmt_end);
        ast_.at(id).a = make_opaque(ast_, start, stmt_end, OpaqueReason::TemplateText);
        return id;
    }
    if (const NodeId stream = stream_command(start, stmt_end); stream != kNoNode) return stream;
    auto statement = [&]() {
        OpaqueReason why = OpaqueReason::None;
        const NodeId id = parse_statement_text(ast_, start, stmt_end, why);
        if (id != kNoNode) return id;
        return make_opaque(ast_, start, stmt_end, why == OpaqueReason::None ? OpaqueReason::LegacyRuntimeError : why);
    };
    // Parse time only (a unit is parsed once, cached by content hash).
    if (stmt.substr(0, 6) == "await ") return statement();  // rt-lint: allow-string-compare parse time
    const auto f0 = stmt.find_first_of(" \t");
    const std::string_view first = f0 == std::string_view::npos ? stmt : stmt.substr(0, f0);
    const bool path_first = first.find('/') != std::string_view::npos;
    const bool multi_token = f0 != std::string_view::npos;
    bool assignment_form = first.find('=') != std::string_view::npos;
    if (!assignment_form && multi_token) {
        const std::string_view rest = trim(stmt.substr(f0));
        const bool declares = rest.size() >= 2 && rest[0] == ':' && rest[1] == '=';
        assignment_form = declares || (!rest.empty() && rest[0] == '=' && rest.size() > 1 && rest[1] != '=');
    }
    bool command = (path_first || multi_token) && !assignment_form;
    bool quoted = false, saw_delim = false;
    char quote = 0;
    int pp = 0, bb = 0, cc = 0;
    for (std::size_t k = 0; k < stmt.size() && command; ++k) {
        const char c = stmt[k];
        if (quoted) { if (c == '\\') ++k; else if (c == quote) quoted = false; continue; }
        if (c == '\'' || c == '"') { quoted = true; quote = c; continue; }
        if (c == '(') ++pp; else if (c == ')') --pp; else if (c == '[') ++bb; else if (c == ']') --bb;
        else if (c == '{') ++cc; else if (c == '}') --cc;
        else if ((c == '=' || c == ':') && !pp && !bb && !cc) { command = false; continue; }
        else continue;
        saw_delim = true;
    }
    if (command && !saw_delim && !pp && !bb && !cc) return ast_.add(NodeKind::Command, start, stmt_end);
    return statement();
}

// `a << b` / `a >> b` at statement level: recognise the operator, parse both
// operands in the original source, and keep a Command node carrying them. A
// shell line whose left side is not an expression (redirection, heredoc) stays
// an ordinary Command. The compiler decides from the inferred receiver kind
// whether this is a stream operation at all.
NodeId StatementParser::stream_command(std::uint32_t start, std::uint32_t stmt_end) {
    const std::string_view stmt = src_.substr(start, stmt_end - start);
    std::size_t op = std::string_view::npos;
    bool insert = false;
    bool quoted = false;
    char quote = 0;
    int parens = 0, brackets = 0, braces = 0;
    for (std::size_t i = 0; i + 1 < stmt.size(); ++i) {
        const char c = stmt[i];
        if (quoted) {
            if (c == '\\') ++i;
            else if (c == quote) quoted = false;
            continue;
        }
        if (c == '\'' || c == '"') { quoted = true; quote = c; continue; }
        if (c == '(') { ++parens; continue; }
        if (c == ')') { --parens; continue; }
        if (c == '[') { ++brackets; continue; }
        if (c == ']') { --brackets; continue; }
        if (c == '{') { ++braces; continue; }
        if (c == '}') { --braces; continue; }
        if (parens || brackets || braces) continue;
        if (c == '<' && stmt[i + 1] == '<') { op = i; insert = true; ++i; }
        else if (c == '>' && stmt[i + 1] == '>') { op = i; insert = false; ++i; }
    }
    if (op == std::string_view::npos) return kNoNode;
    const auto trim_bounds = [&](std::size_t begin, std::size_t end, std::size_t& out_begin,
                                 std::size_t& out_end) {
        while (begin < end && std::isspace(static_cast<unsigned char>(src_[begin]))) ++begin;
        while (end > begin && std::isspace(static_cast<unsigned char>(src_[end - 1]))) --end;
        out_begin = begin;
        out_end = end;
    };
    std::size_t lhs_begin = 0, lhs_end = 0, rhs_begin = 0, rhs_end = 0;
    trim_bounds(start, start + op, lhs_begin, lhs_end);
    trim_bounds(start + op + 2, stmt_end, rhs_begin, rhs_end);
    if (lhs_begin == lhs_end || rhs_begin == rhs_end) return kNoNode;
    const NodeId lhs = expression(static_cast<std::uint32_t>(lhs_begin),
                                  static_cast<std::uint32_t>(lhs_end), true);
    const NodeId rhs = expression(static_cast<std::uint32_t>(rhs_begin),
                                  static_cast<std::uint32_t>(rhs_end), true);
    if (lhs == kNoNode || rhs == kNoNode || ast_.opaque_count(lhs) != 0 || ast_.opaque_count(rhs) != 0)
        return kNoNode;
    const NodeId command = ast_.add(NodeKind::Command, start, stmt_end);
    ast_.at(command).a = lhs;
    ast_.at(command).b = rhs;
    if (insert) ast_.at(command).flags |= kFlagStreamInsert;
    return command;
}

bool parse_block(Ast& ast, std::uint32_t begin, std::uint32_t end, Mode mode,
                 std::vector<NodeId>& out, ParseError& error) {
    StatementParser parser(ast, mode, error);
    return parser.block(begin, end, out);
}

} // namespace nift::rt::detail
