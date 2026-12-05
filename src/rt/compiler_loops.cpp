#include "rt/compiler_loops.h"
#include "rt/module_link.h"

#include "rt/compiler_loops_step.h"

// CP12C slice 2: the default `for` (owner decisions A-D, 2026-10-22).
// This file is the orchestration, the source/header setup and the loop
// epilogue; the per-iteration/body passes are in compiler_loops_step.cpp.
// `break`/`continue` (loop_jump, every loop kind) is at the end: moved
// unchanged from compiler.cpp, which reached rt-lint's 400-line limit.

namespace nift::rt::detail {

bool UnitCompiler::for_loop(const Node& node) {
    ForState state;
    state.node = &node;
    state.header = &ast_.at(node.a);
    state.body = &ast_.at(node.b);
    state.pair = (state.header->flags & kFlagPairBinding) != 0;
    state.names = ast_.list(*state.header);
    state.saved_textual = textual_statement_;
    ++loop_depth_;
    textual_statement_ = false;
    update_flags();
    if (!for_setup(state, node)) return false;
    if (state.error_only) {
        --loop_depth_;
        textual_statement_ = state.saved_textual;
        update_flags();
        return builder_ok();
    }
    if (!for_prepare_bindings(state, node)) return false;
    Loop loop;
    loop.start = state.loop_start;
    loop.try_depth = try_scopes_.size();
    loops_.push_back(loop);
    if (!for_step(state)) return false;
    const bool abandoned = loop_body_abandons_preparation(node.b);
    if (abandoned) { textual_statement_ = true; update_flags(); }
    state.body_regs = block_begin(node.b);
    const bool body_ok = for_emit_body(state);
    block_end(state.body_regs);
    if (abandoned) { textual_statement_ = false; update_flags(); }
    if (!body_ok) return false;
    if (!for_finish(state)) return false;
    return builder_ok();
}

bool UnitCompiler::for_setup(ForState& state, const Node& node) {
    const Node& header = *state.header;
    const Node& iterable = ast_.at(header.a);
    const KindSet source_kinds = kinds(header.a);
    const bool unknown = (source_kinds & kKindUnknown) != 0;
    // D-063: a map/set/stack is iterated as legacy does: a set or a stack as
    // a snapshot array of its members (a stack top first), a map by its typed
    // entries (pair form). The snapshot is taken at the header (a value: the
    // body's mutations of the collection are not seen; legacy materialises
    // sets and stacks the same way and iterates a map's live entry vector).
    const bool keyed = source_kinds == kKindMap || source_kinds == kKindSet || source_kinds == kKindStack;
    if (!unknown && (source_kinds & kKindCollection) && !keyed) return fail(node, "for-collection");
    bool dynamic_pair = false;
    if (unknown) {
        // An imported package's pair loop over an unproved value is legacy's
        // object entry iteration; the run-time iterable check reports others.
        if (state.pair && plan_.linked && plan_.linked->locate(node.begin).module > 0) dynamic_pair = true;
        else return fail(node, "type:for-source");
    }
    const bool has_array = !dynamic_pair &&
        ((source_kinds & kKindArray) != 0 || (keyed && source_kinds != kKindMap));
    const bool has_object = dynamic_pair || (source_kinds & kKindObject) != 0 || source_kinds == kKindMap;
    // R7/R4: an imprecise (or closed array|object union) source is checked by
    // IterCheck against the reached value. The syntax chooses the iteration
    // form; the other run-time form is the ordinary @for error.

    state.mode = state.pair ? 1 : 0;
    state.force_mode = -1;  // the loop always raises at its header; no body runs
    if (!state.pair && has_array) state.mode = 0;
    else if (state.pair && has_object) state.mode = 1;
    else if (!has_array && !has_object) state.force_mode = 2;
    else if (state.pair && has_array) state.force_mode = 3;
    else state.force_mode = source_kinds == kKindMap ? 5 : 4;  // single over an object (5: a map)
    state.error_only = state.force_mode >= 0;

    // Owner ruling (2026-11-01): a map loop visits the entries captured at
    // loop entry; the body's insertions, removals and updates do not reach
    // the active snapshot (M15: the map is re-read live, as an object is).
#if defined(NIFT_COLLECTIONS_MUTANT) && NIFT_COLLECTIONS_MUTANT == 15
    const bool snapshot = keyed && source_kinds != kKindMap;
#else
    const bool snapshot = keyed;
#endif
    if (!state.error_only && !snapshot) for_source_binding(iterable, state.place);
    if (state.place != nullptr) {
        // Keep binding identity stable: declaring the loop name below can
        // reallocate the scope vector and must not scroll the source binding.
        state.source_holder = *state.place;
        state.place = &state.source_holder;
    }
    if (iterable.kind == NodeKind::Ident && !snapshot) state.source_name = text(iterable);
    // B5 (D5; plan §3 Iteration, §8 Q3 rows 5-6; B2 coordinator ruling 1): every loop, over a
    // binding or an expression result, iterates the shallow snapshot taken at entry (the held
    // value, IterCheck c = 1): the length is invariant, the elements are the original references,
    // and the body's mutations change the container, not the active iteration. Legacy's model
    // (live element reads, lazy element locations) and its compiler path are deleted (B5 4).
    // `place`/`source_name` remain only for the vanished-element analysis below.

    if (!state.error_only) {
        if (!temp(state.held) || !expr_to(header.a, state.held)) return false;
        // B2: a result copied out of a freed temporary (a call's window)
        // drops that copy, so a fresh result is held once and needs no
        // entry snapshot.
        const Instr& last = fb_->at(fb_->here() - 1);
        if (last.op == OpCode::Move && last.a == state.held && last.b != state.held && last.b >= fb_->top())
            fb_->emit(OpCode::LoadNull, last.b);
        state.entry = state.held;
        state.entry_temp = false;
        fb_->set_offset(node.begin);
        // c = 1 (B2): the loop holds the value itself; snapshot it if shared.
        fb_->emit(OpCode::IterCheck, state.entry, static_cast<std::uint16_t>(state.mode), 1);
    } else {
        if (iterable.kind == NodeKind::Ident) {
            const Binding* binding = find_binding(text(iterable));
            if (binding != nullptr) {
                if (!for_read_source(*binding, state.entry, state.entry_temp)) return false;
            } else {
                if (!temp(state.held) || !expr_to(header.a, state.held)) return false;
                state.entry = state.held;
            }
        } else {
            if (!temp(state.held) || !expr_to(header.a, state.held)) return false;
            state.entry = state.held;
        }
        fb_->set_offset(node.begin);
        fb_->emit(OpCode::IterCheck, state.entry, static_cast<std::uint16_t>(state.force_mode));
        if (state.entry_temp) for_clear_register(state.entry);
        return true;
    }

    if (!state.pair) {
        if (!temp(state.count)) return false;
        fb_->set_offset(node.begin);
        fb_->emit(OpCode::Length, state.count, state.entry, 0);
    } else {
        if (!temp(state.keys)) return false;
        fb_->set_offset(node.begin);
        fb_->emit(OpCode::ObjectKeys, state.keys, state.entry);
        if (!temp(state.count)) return false;
        fb_->emit(OpCode::Length, state.count, state.keys, 0);
    }
    if (state.entry_temp) for_clear_register(state.entry);
    return true;
}

bool UnitCompiler::for_finish(ForState& state) {
    const Node& node = *state.node;
    // Advance; `continue` lands here (or, in M3, on the condition).
    const std::size_t increment = fb_->here();
    block_clear(state.body_regs);  // CP17 unwind release: the end of an iteration (also `continue`)
#if defined(NIFT_FOR_MUTANT) && NIFT_FOR_MUTANT == 4
    for (std::size_t at : loops_.back().continues) fb_->patch(at, state.loop_start);  // M3: no advance
#else
    for (std::size_t at : loops_.back().continues) fb_->patch(at, increment);
#endif
    fb_->set_offset(node.begin);
    if (state.body_start != 0)
        fb_->patch(fb_->emit(OpCode::JmpIncLt, state.index, state.count), state.body_start);

    // Clean up iterator state on every normal/break exit (M4: breaks skip it).
    const std::size_t cleanup = fb_->here();
    block_clear(state.body_regs);  // `break` leaves the body without its iteration end
    for (std::size_t at : state.exits) fb_->patch(at, cleanup);
#if !(defined(NIFT_FOR_MUTANT) && NIFT_FOR_MUTANT == 5)
    for (std::size_t at : loops_.back().breaks) fb_->patch(at, cleanup);
#endif
    if (state.pair) for_clear_register(state.keys);
    for_clear_register(state.held);
    if (state.has_loop) for_clear_register(state.loop_binding.reg);
    for_clear_register(state.first_binding.reg);
    if (state.pair) for_clear_register(state.second_binding.reg);
#if defined(NIFT_FOR_MUTANT) && NIFT_FOR_MUTANT == 5
    const std::size_t after_cleanup = fb_->here();
    for (std::size_t at : loops_.back().breaks) fb_->patch(at, after_cleanup);
#endif

    loops_.pop_back();
    scopes_.pop();
    --loop_depth_;
    textual_statement_ = state.saved_textual;
    update_flags();
    if (!statement_preparable(node)) return fail(node, "prepared-unpreparable");
    return builder_ok();
}

// `while` (moved from compiler.cpp: rt-lint file length, D-NEXT-refsem D9).
bool UnitCompiler::while_loop(const Node& node) {
    // A `while` always runs on legacy's prepared evaluator (its condition and
    // body), wherever it is; its condition must be one that evaluator accepts.
    ++loop_depth_;
    const bool saved_textual = textual_statement_;
    textual_statement_ = false;
    update_flags();
    Loop loop;
    loop.start = fb_->here();
    if (plan_.coroutines) fb_->emit(OpCode::Yield);  // CP22: a safepoint every iteration (continue included)
    loop.try_depth = try_scopes_.size();
    loops_.push_back(loop);
    std::vector<std::size_t> exits;
    bool ok = false;
    {
        const OrderScope order_scope(order_ctx_, {node.a, 0, 0});
        ok = false_jump(node.a, exits);
    }
    BlockRegs body_regs;
    if (ok) {
        scopes_.push();
        const std::uint16_t mark = fb_->top();
        const bool abandoned = loop_body_abandons_preparation(node.b);
        if (abandoned) { textual_statement_ = true; update_flags(); }
        body_regs = block_begin(node.b);
        ok = statements(ast_.at(node.b));
        block_end(body_regs);
        if (abandoned) { textual_statement_ = false; update_flags(); }
        fb_->release_to(mark);
        scopes_.pop();
    }
    if (ok) {
        // CP17 unwind release: clear the body at each iteration end (`continue` too) and at the exit.
        fb_->set_offset(node.begin);
        const std::size_t iteration_end = fb_->here();
        block_clear(body_regs);
        for (std::size_t at : loops_.back().continues) fb_->patch(at, iteration_end);
        const std::size_t back = fb_->emit(OpCode::Jmp);
        fb_->patch(back, loops_.back().start);
        for (std::size_t at : exits) fb_->patch(at, fb_->here());
        for (std::size_t at : loops_.back().breaks) fb_->patch(at, fb_->here());
        block_clear(body_regs);
    }
    loops_.pop_back();
    if (ok && !statement_preparable(node)) ok = fail(node, "prepared-unpreparable");
    --loop_depth_;
    textual_statement_ = saved_textual;
    update_flags();
    return ok && builder_ok();
}

bool UnitCompiler::loop_jump(const Node& node) {
    if (loops_.empty()) return fail(node, "jump-outside-loop");
    fb_->set_offset(node.begin);
    const std::size_t exited = try_scopes_.size() - loops_.back().try_depth;
    for (std::size_t k = 0; k < exited; ++k) fb_->emit(OpCode::TryEnd, 0, 0, 1);
    const std::size_t at = fb_->emit(OpCode::Jmp);
    if (node.kind == NodeKind::Break) loops_.back().breaks.push_back(at);
    else loops_.back().continues.push_back(at);
    return builder_ok();
}

} // namespace nift::rt::detail
