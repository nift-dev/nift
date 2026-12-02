#include "rt/expr_stream.h"
// rt-lint: cold-file stream insertion/extraction expression syntax

namespace nift::rt::detail {

bool ExprParser::stream_operator(bool& insert) const {
    if (tok_.kind != Tok::Lt && tok_.kind != Tok::Gt) return false;
    Lexer probe = lex_;
    const Token next = probe.next();
    if (next.kind != tok_.kind || next.begin != tok_.end) return false;
    insert = tok_.kind == Tok::Lt;
    return true;
}

NodeId ExprParser::stream_infix(NodeId left, bool insert, std::uint32_t begin) {
    advance();  // the second `<` or `>`
    advance();
    const NodeId right = parse(kRelational + 1);
    if (right == kNoNode) return kNoNode;
    return node2(NodeKind::Binary, insert ? Op::StreamInsert : Op::StreamExtract, begin, left, right);
}

bool ExprParser::try_stream_infix(NodeId& left, int min_prec, std::uint32_t begin) {
    bool insert = false;
    if (min_prec > kRelational || !stream_operator(insert)) return false;
    left = stream_infix(left, insert, begin);
    return true;
}

} // namespace nift::rt::detail
