#include "rt/compiler_computed_store.h"

#include "rt/atom.h"

// Owner decision (2026-12-13): a computed receiver (call result, member/index
// read, nested path) is evaluated once as a value; the ordinary SetIndex
// runtime protocol validates and commits the mutation. No write-back: the
// receiver is not a binding.

namespace nift::rt::detail {

bool UnitCompiler::computed_element_store(const Node& node, const Node& target, const std::uint16_t* result) {
    const std::uint16_t mark = fb_->top();
    std::uint16_t receiver = 0, key = 0, value = 0;
    if (!expr_any(target.a, receiver) || !retain_receiver(receiver, receiver < mark, node.b) ||
        !expr_any(node.b, value) || !expr_any(target.b, key))
        return false;
    fb_->set_offset(node.begin);
    const std::size_t at = fb_->emit(OpCode::SetIndex, receiver, key, value);
    fb_->note(at, std::string(text(ast_.at(target.b))));
    if (result) assignment_value(*result, value);
    fb_->release_to(mark);
    return true;
}

} // namespace nift::rt::detail
