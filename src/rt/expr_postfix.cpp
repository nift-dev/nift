// Postfix links of the Runtime 2.0 expression parser (see expr_postfix.h).
#include "rt/expr_postfix.h"
#include "rt/expr_literals.h"
#include "Json.h"
#include "rt/native_qualifier.h"

#include <algorithm>
#include <iterator>

namespace nift::rt::detail {

bool ExprParser::whole_output_call() const {
    if (!is(Tok::Ident)) return false;
    const std::string_view name = src_.substr(tok_.begin, tok_.end - tok_.begin);
    const bool output = name == "print" || name == "err" || name == "warn";  // rt-lint: allow-string-compare top level
    if (!output) return false;
    Lexer probe = lex_;
    Token token = probe.next();
    if (token.kind != Tok::LParen) return false;
    int depth = 0;
    do {
        if (token.kind == Tok::End || token.kind == Tok::Bad) return false;
        if (token.kind == Tok::LParen) ++depth;
        else if (token.kind == Tok::RParen) --depth;
        if (depth == 0) break;
        token = probe.next();
    } while (true);
    return probe.next().kind == Tok::End;
}

bool known_method(std::string_view name) {
    static constexpr std::string_view kKnown[] = {
        "abs", "all", "any", "append", "arg", "cat", "ceil", "chunk", "close", "compare_exchange", "contains", "copy",
        "count", "count_by", "cwd", "decode", "done", "drop", "elapsed", "empty", "encode", "ends_with", "entries",
        "env", "eof", "exchange", "exists", "fetch_add", "fetch_sub", "filter", "find", "find_index", "first",
        "flatten", "floor", "flush", "from_entries", "get", "group_by", "group_by_each", "has", "indexOf",
        "index_by", "index_of", "insert", "insert_after", "insert_before", "join", "keys", "last", "last_index_of",
        "length", "load", "lock", "locked", "map", "max", "max_by", "merge", "merge_deep", "min", "min_by",
        "modified", "move", "omit", "open", "partition", "path", "pause", "paused", "pick", "pipe", "prepend",
        "read", "read_all", "read_all_bytes", "read_bytes", "read_line", "read_val", "reduce", "remove", "replace",
        "replace_once", "reset", "resume", "revert", "round", "run", "running", "save", "seek", "set", "size",
        "slice", "sort_by", "split", "spread", "start", "starts_with", "status", "stderr", "stderr_to_stdout",
        "stdin", "stdin_text", "stdout", "stop", "store",
        "substr", "sum", "take", "tell", "to_double", "to_int", "to_lower", "to_string", "to_upper", "trim",
        "trim_end", "trim_start", "try_lock", "unique", "unique_by", "unlock", "values", "write", "write_bytes",
        "write_line", "write_val"};
    return std::binary_search(std::begin(kKnown), std::end(kKnown), name);
}

bool presentation_method(std::string_view name) {
    static constexpr std::string_view kPresentation[] = {"highlight", "prettify", "stringify"};
    return std::binary_search(std::begin(kPresentation), std::end(kPresentation), name);
}

// The receiver test of legacy final_postfix: no ":=" and no operator
// character at depth 0 outside quotes.
bool ExprParser::receiver_ok(std::uint32_t begin, std::uint32_t end) const {
    const std::string_view text = src_.substr(begin, end - begin);
    if (text.find(":=") != std::string_view::npos) return false;
    bool quoted = false;
    char quote = 0;
    int depth = 0;
    for (std::size_t k = 0; k < text.size(); ++k) {
        const char c = text[k];
        if (quoted) {
            if (c == '\\') ++k;
            else if (c == quote) quoted = false;
            continue;
        }
        if (c == '\'' || c == '"') { quoted = true; quote = c; continue; }
        // L6: legacy reads a `native::name(` head as `name(` (rt/native_qualifier.h); its `::` is no operator.
#if !(defined(NIFT_L6_MUTANT) && NIFT_L6_MUTANT == 5)  // test-only: `::` read as an operator
        if (text.substr(k, kNativeQualifier.size()) == kNativeQualifier) { k += kNativeQualifier.size() - 1; continue; }
#endif
        if (c == '(' || c == '[' || c == '{') ++depth;
        else if (c == ')' || c == ']' || c == '}') --depth;
        else if (c == '?' && k + 1 < text.size() && (text[k + 1] == '.' || text[k + 1] == '[')) {
            // R7: a safe postfix link (`?.` / `?[`) is part of the receiver.
        } else if (depth == 0 && std::string_view("+-*/%<>=!&|?:,").find(c) != std::string_view::npos)
            return false;
    }
    return true;
}

// Call shapes the legacy evaluator dispatches (everything else is "unknown
// value or malformed expression" or depends on the receiver's run-time type):
//   name(args), name.member...member(args) (also with ?.), and
//   receiver.known_method(args) and receiver.presentation_method() for any
//   receiver passing receiver_ok.
bool ExprParser::callable_shape(NodeId callee, std::uint32_t last_dot, bool empty_call) const {
    const Node& node = ast_.at(callee);
    if (node.kind == NodeKind::Ident) return name_base_;
    if ((node.kind == NodeKind::Member || node.kind == NodeKind::SafeMember) &&
        receiver_ok(node.begin, last_dot)) {
        const std::string_view method = ast_.text(ast_.at(node.b));
        if (node.kind == NodeKind::SafeMember || known_method(method) ||
            (empty_call && presentation_method(method))) return true;
    }
    if (!name_base_) return false;
    NodeId link = callee;
    while (ast_.at(link).kind == NodeKind::Member || ast_.at(link).kind == NodeKind::SafeMember) link = ast_.at(link).a;
    return ast_.at(link).kind == NodeKind::Ident;
}

// Postfix links: call, .name, [index], ?.name, ?[index]. Regular only without
// whitespace before the link or after the dot (legacy rejects `x [0]`,
// `o . a`, `o?. a`), on a plain name (literals, collections and parenthesised
// expressions take only a known method call), with an index that contains no
// brackets (legacy matches them naively), and with a callable_shape callee.
// Each link counts toward the nesting bound (legacy evaluates the receiver
// one level deeper).
NodeId ExprParser::postfix(NodeId node, std::uint32_t begin) {
    if (node == kNoNode) return kNoNode;
    const bool name_base = name_base_;
    const bool member_base = name_base || collection_base_ || grouped_base_;
    // Admit the zero-argument conversion without opening other scalar postfix forms.
    constexpr std::string_view conversion = ".to_string()";
    const NodeKind head = ast_.at(node).kind;
    const bool scalar_head = head == NodeKind::Number || head == NodeKind::True || head == NodeKind::False ||
                             head == NodeKind::Null;
    int links = 0, charged = 0;
    struct Release {
        int& count;
        ~Release() { expression_depth() -= count; }
    } release{charged};
    std::uint32_t last_dot = 0;
    bool safe = false;
    while (is(Tok::LParen) || is(Tok::Dot) || is(Tok::QuestionDot) || is(Tok::LBracket) || is(Tok::QuestionBracket)) {
        if (tok_.begin != prev_end_) {
            // Legacy accepts horizontal spacing before the delimiter of a
            // split call on a bare binding. Leave grouped and chained receivers
            // and all other irregular postfix forms on the conservative path.
            const Node& callee = ast_.at(node);
            const bool bare_split = is(Tok::LParen) && name_base && links == 1 &&
                                    callee.kind == NodeKind::Member &&
                                    ast_.at(callee.a).kind == NodeKind::Ident &&
                                    ast_.text(ast_.at(callee.b)) == "split";  // rt-lint: allow-string-compare parse
            const auto gap = src_.substr(prev_end_, tok_.begin - prev_end_);
            if (!bare_split || gap.find_first_not_of(" \t") != std::string_view::npos)
                return fail(OpaqueReason::LegacyRuntimeError);
        }
        if (scalar_head && (links >= 2 ||
            (links == 0 && (end_ - tok_.begin < conversion.size() ||
                            src_.substr(tok_.begin, conversion.size()) != conversion))))
            return fail(OpaqueReason::LegacyRuntimeError);
        ++links;
        // A call link recurses through unit()/parse() for its arguments, which
        // already charges the nesting guard; charging it here too counted every
        // nested call or method step twice, half of legacy's depth. Member and
        // index receiver links stay charged (an index expression has its own
        // parse guard).
        if (!is(Tok::LParen)) {
            ++charged;
            if (++expression_depth() > kMaxExpressionDepth) return fail(OpaqueReason::NestingLimit);
        }
        if (is(Tok::LParen)) {
            name_base_ = name_base;
            Lexer probe = lex_;
            const Token after = probe.peek();
            const bool empty_call = after.kind == Tok::RParen && after.begin == tok_.end;
            if (!callable_shape(node, last_dot, empty_call)) return fail(OpaqueReason::LegacyRuntimeError);
            node = call(node, begin);
            if (node == kNoNode) return kNoNode;
            continue;
        }
        if (is(Tok::Dot) || is(Tok::QuestionDot)) {
            const NodeKind kind = is(Tok::Dot) ? NodeKind::Member : NodeKind::SafeMember;
            safe = safe || kind == NodeKind::SafeMember;
            last_dot = tok_.begin;
            advance();
            if (!is(Tok::Ident) || tok_.begin != prev_end_) return fail(OpaqueReason::LegacyRuntimeError);
            if (!member_base) {
                // Only a known or presentation method call is regular on a
                // literal or parenthesised receiver.
                Lexer probe = lex_;
                const Token after = probe.next();
                const Token close = probe.next();
                const bool called = after.kind == Tok::LParen && after.begin == tok_.end;
                const bool empty = called && close.kind == Tok::RParen && close.begin == after.end;
                const std::string_view method = src_.substr(tok_.begin, tok_.end - tok_.begin);
                const bool regular = known_method(method) || (empty && presentation_method(method));
                if (kind != NodeKind::Member || !called || !regular) return fail(OpaqueReason::LegacyRuntimeError);
            }
            const NodeId name = leaf(NodeKind::Ident, tok_);
            advance();
            node = node2(kind, Op::None, begin, node, name);
            continue;
        }
        if (!member_base) return fail(OpaqueReason::LegacyRuntimeError);
        const NodeKind kind = is(Tok::LBracket) ? NodeKind::Index : NodeKind::SafeIndex;
        safe = safe || kind == NodeKind::SafeIndex;
        const std::uint32_t open_end = tok_.end;
        advance();
        ++nesting_;
        const NodeId index = unit();
        --nesting_;
        if (index == kNoNode) return kNoNode;
        if (!is(Tok::RBracket)) return fail(OpaqueReason::LegacyRuntimeError);
        const std::string_view inner = src_.substr(open_end, tok_.begin - open_end);
        if (inner.find_first_of("[]") != std::string_view::npos) return fail(OpaqueReason::LegacyRuntimeError);
        advance();
        node = node2(kind, Op::None, begin, node, index);
    }
    // With `?.`/`?[` in the chain legacy's operator splitting misreads the
    // unit (`!n?[0]`, `1 <= o?.k` differ from their parenthesised forms):
    // regular only as a whole unit.
    if (safe && (begin != unit_begin_ || !unit_end())) return fail(OpaqueReason::IrregularLegacyParse);
    return node;
}

NodeId ExprParser::call(NodeId callee, std::uint32_t begin) {
    const Token open = tok_;
    advance();
    // `h( )`: legacy "expression cannot be empty" (a whitespace-only list).
    if (is(Tok::RParen) && tok_.begin != open.end) return fail(OpaqueReason::LegacyRuntimeError);
    // F5 (D-102): a direct `$[` literal argument is raw, except for the output family (print, err, warn), which
    // interpolates, and a method named write/write_line/write_val, decided only by its receiver at run time.
    const Node& head = ast_.at(callee);
    const bool member = head.kind == NodeKind::Member || head.kind == NodeKind::SafeMember;
    const std::string_view name = ast_.text(member ? ast_.at(head.b) : head);
    const bool output = head.kind == NodeKind::Ident &&
                        (name == "print" || name == "err" || name == "warn");  // rt-lint: allow-string-compare parse
    const bool stream = member && (name == "write" ||  // rt-lint: allow-string-compare parse time
                                   name == "write_line" || name == "write_val");  // rt-lint: allow-string-compare
#if defined(NIFT_C145_MUTANT) && NIFT_C145_MUTANT == 2  // mutant 2: the output family takes raw literals too
    const Literals literals = stream ? Literals::Ambiguous : Literals::Raw;
#else
    const Literals literals = output ? Literals::Interpolate : stream ? Literals::Ambiguous : Literals::Raw;
#endif
    // Only a whole top-level output call gets legacy's baseline discount.
    // A print/err/warn under an assignment, array, argument or operator is a
    // nested expression and must be charged normally.
    const bool discount = output && allow_output_discount_;
    if (discount) { allow_output_discount_ = false; --expression_depth(); }
    const NodeId args = sequence(NodeKind::Call, Tok::RParen, open.begin, true, literals);
    if (discount) ++expression_depth();
    if (args == kNoNode) return kNoNode;
    ast_.at(args).a = callee;
    ast_.at(args).begin = begin;
    return args;
}

bool verbatim_literal_ok(const Ast& ast, NodeId item) {
    const Node& node = ast.at(item);
    if (node.kind != NodeKind::String) return true;
    const std::string_view text = ast.text(node);
    return text.find('\\') == std::string_view::npos && text.find("$[") == std::string_view::npos;
}

// Legacy scans condition separators through braces. A complete JSON literal
// without those separators needs no evaluation or legacy parse inside it.
bool condition_object_is_json(std::string_view source, std::uint32_t begin, std::uint32_t end) {
    std::uint32_t close = 0;
    if (!find_balanced(source, begin, end, '{', '}', close)) return false;
    const auto literal = source.substr(begin, close + 1 - begin);
    if (literal.find_first_of("<>=!&|?$") != std::string_view::npos) return false;
    json::Document document;
    std::string error;
    return nift_json::parse(std::string(literal), document, error);
}

} // namespace nift::rt::detail
