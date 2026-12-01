#include "rt/compiler_paths.h"

#include "rt/module_link.h"
#include "rt/source_scan.h"
#include "rt/vm_mutants.h"

#include <algorithm>
#include <string>

namespace nift::rt::detail {

// The start of a parenthesised receiver of an outer postfix link. After the
// member read, a run of closing parens directly followed by `.`, `[` or `(`
// is the receiver-group boundary; the matching opening paren is legacy's
// diagnostic position (`(o.zz)[0]`, `((o).zz)[0]`, `((o.zz))[0]`,
// `((o).zz).length()`). A closing paren of an enclosing call is rejected.
bool grouped_receiver_group_start(const std::string_view src, const Node& member,
                                  std::uint32_t& start, bool& call_link) {
    const auto blank = [](char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; };
    const auto skip = [&](std::uint32_t at) {
        while (at < src.size() && blank(src[at])) ++at;
        return at;
    };
    std::uint32_t at = member.end, close = kNoNode;
    while (at < src.size()) {
        const std::uint32_t paren = skip(at);
        if (paren >= src.size() || src[paren] != ')') break;
        close = paren;
        at = paren + 1;
        const std::uint32_t next = skip(at);
        if (next < src.size() && src[next] == ')') { at = next; continue; }
        break;
    }
    if (close == kNoNode) return false;
    const std::uint32_t link = skip(at);
    if (link >= src.size() || (src[link] != '.' && src[link] != '[' && src[link] != '(')) return false;
    call_link = src[link] == '(';
    if (src[link] == '.') {  // a method link: dot, name, then `(`
        std::uint32_t p = link + 1;
        while (p < src.size() && ((src[p] >= 'a' && src[p] <= 'z') || (src[p] >= 'A' && src[p] <= 'Z') ||
                                  (src[p] >= '0' && src[p] <= '9') || src[p] == '_' || src[p] == '$')) ++p;
        call_link = skip(p) < src.size() && src[skip(p)] == '(';
    }
    std::vector<std::uint32_t> opens;
    bool quoted = false;
    char quote = 0;
    for (std::uint32_t i = 0; i <= close; ++i) {
        const char c = src[i];
        if (quoted) {
            if (c == '\\') ++i;
            else if (c == quote) quoted = false;
            continue;
        }
        if (c == '\'' || c == '"') { quoted = true; quote = c; continue; }
        if (c == '(') opens.push_back(i);
        else if (c == ')') {
            if (opens.empty()) return false;
            const std::uint32_t open = opens.back();
            opens.pop_back();
            if (i != close) continue;
            std::uint32_t before = open;
            while (before > 0 && blank(src[before - 1])) --before;
            if (before > 0) {
                const char p = src[before - 1];
                if ((p >= 'a' && p <= 'z') || (p >= 'A' && p <= 'Z') || (p >= '0' && p <= '9') ||
                    p == '_' || p == '$' || p == ')' || p == ']' || p == '}')
                    return false;  // a call's argument list, not a receiver group
            }
            start = open;
            return true;
        }
    }
    return false;
}
// The print argument reaches `target` through member/index links only, with no
// call, binary operation or other wrapper in between. That is the shape legacy
// resolves textually in loop code: `print((o).zz)`, `print((o).zz[0])`,
// `print((o).a.zz[0])`; a call or binary wrapper keeps canonical wording.
std::uint32_t member_enclosing_group_start(const std::string_view src, const Node& member) {
    const auto blank = [](char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; };
    std::uint32_t start = member.begin;
    while (start > 0) {
        std::uint32_t before = start;
        while (before > 0 && blank(src[before - 1])) --before;
        if (before == 0 || src[before - 1] != '(') break;
        start = before - 1;
    }
    return start;
}

bool print_arg_postfix_path(const Ast& ast, const Node* print_arg, const Node& target) {
    for (const Node* node = print_arg; node != nullptr; node = node->a == kNoNode ? nullptr : &ast.at(node->a)) {
        if (node == &target) return true;
        if (node->kind != NodeKind::Member && node->kind != NodeKind::Index) return false;
    }
    return false;
}

bool UnitCompiler::argument_path(const Node& node, std::string& note) {
    if (call_args_ == 0) return true;
    // A member/index read nested inside a larger argument expression is an
    // ordinary value read only in imported package code; entry scripts keep
    // the conservative location refusal.
    if (path_arg_ == kNoNode) {
        if (path_allow_nested_) return true;
        return fail(node, "path-in-call-argument");
    }
    const bool top = path_arg_ != kNoNode && &node == &ast_.at(path_arg_);
    if (!top && (path_chain_ == kNoNode || &node != &ast_.at(path_chain_)))
        return fail(node, "path-in-call-argument");
    const KindSet k = kinds(path_arg_);
    bool scalar = k != 0 && (k & ~kKindScalar) == 0;
    MUTATE_PATH_SCALAR(scalar);
    if (top && !scalar) return fail(node, "path-in-call-argument");
    if (module_names_ != nullptr && !module_names_->empty()) {
        NodeId root = path_arg_;  // records20k: a path rooted at a module's binding is its location
        while (ast_.at(root).kind == NodeKind::Member || ast_.at(root).kind == NodeKind::Index) root = ast_.at(root).a;
        const Node& base = ast_.at(root);
        if (base.kind == NodeKind::Ident &&
            std::find(module_names_->begin(), module_names_->end(), text(base)) != module_names_->end())
            return fail(node, "path-in-call-argument:imported");
    }
    note = std::string(text(ast_.at(path_arg_)));
    path_chain_ = node.a;
    return true;
}
// The outermost member/index chain `node` belongs to (D1, path wording):
// legacy resolves a postfix path operand as one text and quotes all of it in
// an index message (`a[5].y`: 'a[5].y'); a method call or parentheses end the
// chain. Sets the chain for `node`'s receiver, compiled next.
const Node& UnitCompiler::chain_enter(const Node& node) {
    const Node& top = chain_next_ == &node ? *chain_top_ : node;
    const std::string_view src = ast_.source();
    std::uint32_t at = ast_.at(node.a).end;
    while (at < src.size() && (src[at] == ' ' || src[at] == '\t' || src[at] == '\n' || src[at] == '\r')) ++at;
    const char joint = node.kind == NodeKind::Member ? '.' : '[';
    chain_top_ = &top;
    chain_next_ = at < src.size() && src[at] == joint ? &ast_.at(node.a) : nullptr;
    return top;
}

// D3 (path wording): legacy's textual evaluator resolves a path whose
// receiver has an index other than plain digits (`a[j].k`, `w["y"].k`,
// `a[ 1 ].k`) as one text, and a missing member is reported as `JSON value
// '<receiver>' has no member 'k'`; with digit indexes only, or on its
// prepared evaluator (loop code, functions called from it), as `value has no
// member: k`, except for a path that is a print argument by itself, which it
// resolves as text there too.
bool UnitCompiler::receiver_text_wording(const Node& node, const Node& chain) const {
    if (loop_reachable() && print_arg_ != &chain) return false;
    const std::string_view src = ast_.source();
    for (const Node* n = &ast_.at(node.a); n->kind == NodeKind::Member || n->kind == NodeKind::Index;
         n = &ast_.at(n->a)) {
        if (n->kind != NodeKind::Index) continue;
        const std::uint32_t open = detail::find_in(src, "[", ast_.at(n->a).end, n->end);
        if (open + 1 >= n->end) return true;
        const std::string_view key = src.substr(open + 1, n->end - 1 - (open + 1));
        if (key.empty() || key.find_first_not_of("0123456789") != std::string_view::npos) return true;
    }
    return false;
}

} // namespace nift::rt::detail
