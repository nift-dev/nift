#include "rt/compiler_safe.h"

namespace nift::rt::detail {

bool UnitCompiler::safe_chain(NodeId id) const {
    if (id == kNoNode) return false;
    const Node& node = ast_.at(id);
    switch (node.kind) {
        case NodeKind::SafeMember: case NodeKind::SafeIndex: return true;
        case NodeKind::Member: case NodeKind::Index:
            if (grouped_receiver_root(node)) return false;
            return safe_chain(node.a);
        case NodeKind::Call: {
            // A call propagates a safe short-circuit only when its callee is a
            // safe link whose receiver can be null. An ordinary null result of
            // a call after a non-null safe receiver does not short-circuit.
            const Node& callee = ast_.at(node.a);
            if (callee.kind != NodeKind::SafeMember && callee.kind != NodeKind::SafeIndex &&
                !safe_chain(callee.a)) return false;
            const KindSet receiver = kinds(callee.a);
            return receiver == 0 || (receiver & (kKindNull | kKindUnknown)) != 0;
        }
        default: return false;
    }
}

bool UnitCompiler::grouped_callee(const Node& callee) const {
    const std::string_view src = ast_.source();
    std::uint32_t begin = callee.begin, end = callee.end;
    bool grouped = false;
    while (begin > 0 && end < src.size()) {
        std::uint32_t open = begin;
        while (open > 0 && (src[open - 1] == ' ' || src[open - 1] == '\t')) --open;
        if (open == 0 || src[open - 1] != '(') break;
        std::uint32_t close = end;
        while (close < src.size() && (src[close] == ' ' || src[close] == '\t')) ++close;
        if (close >= src.size() || src[close] != ')') break;
        begin = open - 1;
        end = close + 1;
        grouped = true;
    }
    return grouped;
}

bool UnitCompiler::chain_root(NodeId id) const {
    if (id >= parents_.size()) return true;
    const NodeId parent = parents_[id];
    if (parent == kNoNode) return true;
    const Node& p = ast_.at(parent);
    if ((p.kind == NodeKind::Member || p.kind == NodeKind::Index ||
         p.kind == NodeKind::SafeMember || p.kind == NodeKind::SafeIndex) && p.a == id)
        return grouped_receiver_root(p);  // a group terminates the safe suffix
    return !(p.kind == NodeKind::Call && p.a == id);
}

bool UnitCompiler::chain_contains_safe(NodeId id) const {
    if (id == kNoNode) return false;
    const Node& node = ast_.at(id);
    switch (node.kind) {
        case NodeKind::SafeMember: case NodeKind::SafeIndex: return true;
        case NodeKind::Member: case NodeKind::Index:
            if (grouped_receiver_root(node)) return false;
            return chain_contains_safe(node.a);
        case NodeKind::Call:
            if (grouped_receiver_root(node)) return false;
            return chain_contains_safe(node.a);
        default: return false;
    }
}

// Emit a safe-link short-circuit. Inside a postfix chain every such branch
// lands after the whole chain and writes the chain's result register; the
// later plain links are never entered, so a later ordinary null value cannot
// be mistaken for a short-circuit.
bool UnitCompiler::safe_short(std::uint16_t fallback, std::size_t& jump) {
    const bool chained = !chains_.empty();
    const std::uint16_t result = chained ? chains_.back().result_reg : fallback;
    fb_->emit(OpCode::LoadNull, result);
    jump = fb_->emit(OpCode::Jmp);
    if (chained) chains_.back().exits.push_back(jump);
    return chained;
}

// CP10 accepts some postfix spellings legacy reads differently (whitespace
// before `.`/`[`/`(`, postfix on literals, calls on non-name callees,
// trailing commas). Admit irregular spellings only where their shape and
// legacy behavior are established.
} // namespace nift::rt::detail
