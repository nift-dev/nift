#include "rt/vm_handles.h"
#include "rt/vm_coro.h"
#include "rt/parallel_task.h"

#include "rt/handles/file_resource.h"
#include "rt/host/process_handles.h"
#include "rt/cell.h"
#include "rt/natives/host_file_handles.h"
#include "rt/natives/host_stream_handles.h"

#include <algorithm>
#include <new>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include <string_view>

namespace nift::rt {

// Vm::~Vm is in vm_parallel_cleanup.cpp (workers settle before the table shuts down).

VmResult Vm::finish_session_resources(bool cancelled) {
    VmResult result;
    // Item 4: no worker may outlive the session's resource contexts. A
    // persistent session may still hold parked tasks: cancel them on an
    // interrupted close, otherwise let structured completion finish. Output
    // produced while draining goes through the session's output sink.
    if (coro_ && session_globals_) {
        if (cancelled) Coro::cancel_descendants(*this, 0);
        std::string output;
        VmResult drained = session_finish_coroutines(output);
        if (result.reason == StopReason::None && drained.reason != StopReason::None) result = std::move(drained);
        if (!output.empty() && options_.flush) options_.flush(output, options_.flush_context);
    }
    coro_abort_parallel();
    if (cancelled && handle_context_open_) handle_table_.cancel_context(handle_context_);
    if (options_.return_value) *options_.return_value = Value();
    if (options_.session_globals) for (auto& value : *options_.session_globals) {
        if (cancelled && is_cell(value) && value.refcount() == 1)
            abandon_unwound_handle(cell_of(value)->value);
        value = Value();
    }
    close_handle_runtime(result, cancelled);
    return result;
}

void Vm::complete_run(VmResult& result) {
#if defined(NIFT_SESSION_RESOURCE_MUTANT) && NIFT_SESSION_RESOURCE_MUTANT == 1
    close_handle_runtime(result);
#else
    if (!options_.session_globals) close_handle_runtime(result);
#endif
    result_stats(result);
}

void Vm::open_handle_runtime() {
    handles::KindSpec file_spec;
    file_spec.name = "file";
    file_spec.cleanup = natives::cleanup_file;
    handle_table_.register_typed_kind<handles::FileResource>(HandleKind::File, file_spec);
    handles::KindSpec stream_spec;
    stream_spec.name = "stream";
    stream_spec.cleanup = natives::cleanup_stream;
    handle_table_.register_typed_kind<handles::StreamResource>(HandleKind::Stream, stream_spec);
    host::register_command_kind(handle_table_);
    host::register_process_kind(handle_table_);
    handle_context_open_ =
        handle_table_.open_context(handles::ContextKind::Script, handles::kDetached, handle_context_, "script") ==
        HandleStatus::Ok;
}

void Vm::abandon_unwound_handle(const Value& value) {
    if (handle_context_open_) natives::abandon_file_on_unwind(handle_table_, handle_context_, value);
}

namespace {
bool is_unwound_container(Kind kind) {
    switch (kind) {
        case Kind::Cell: case Kind::Function: case Kind::Array: case Kind::Object: case Kind::Struct:
        case Kind::Collection: return true;
        default: return false;
    }
}

template <class F> void for_each_container_value(HeapObject* object, F&& fn) {
    switch (object->kind()) {
        case Kind::Cell: fn(static_cast<CellObject*>(object)->value); break;
        case Kind::Function:
            for (const Value& upvalue : static_cast<FunctionObject*>(object)->upvalues) fn(upvalue);
            break;
        case Kind::Array:
            for (const Value& item : static_cast<ArrayObject*>(object)->items) fn(item);
            break;
        case Kind::Object:
            for (const auto& entry : static_cast<ObjectObject*>(object)->entries) fn(entry.second);
            break;
        case Kind::Struct:
            for (const auto& field : static_cast<StructObject*>(object)->fields) fn(field.second);
            break;
        case Kind::Collection:
            for (const Value& item : static_cast<CollectionObject*>(object)->items) fn(item);
            break;
        default: break;
    }
}
} // namespace

void Vm::abandon_unwound_values(const std::vector<Value*>& roots) {
    if (!handle_context_open_ || roots.empty()) return;
    std::vector<Value*> unique_roots;
    std::unordered_set<Value*> root_slots;
    for (Value* root : roots)
        if (root != nullptr && root_slots.insert(root).second) unique_roots.push_back(root);
    std::unordered_set<HeapObject*> marked;
    std::unordered_map<HeapObject*, std::size_t> incoming;
    std::vector<HeapObject*> work;
    const auto mark = [&](const Value& value) {
        if (value.is(Kind::Handle) || !value.is_heap() || !is_unwound_container(value.kind())) return;
        HeapObject* object = value.heap();
        ++incoming[object];
        if (marked.insert(object).second) work.push_back(object);
    };
    for (const Value* root : unique_roots) mark(*root);
    while (!work.empty()) {
        HeapObject* object = work.back();
        work.pop_back();
        for_each_container_value(object, mark);
    }
    // An object with references outside the dying graph survives; everything it
    // reaches also survives. Objects left over are unreachable (shared or cyclic)
    // and their handle references are dying.
    std::unordered_set<HeapObject*> surviving;
    std::vector<HeapObject*> queue;
    for (HeapObject* object : marked)
        if (incoming[object] < object->refcount) {
            surviving.insert(object);
            queue.push_back(object);
        }
    while (!queue.empty()) {
        HeapObject* object = queue.back();
        queue.pop_back();
        for_each_container_value(object, [&](const Value& child) {
            if (child.is(Kind::Handle) || !child.is_heap() || !is_unwound_container(child.kind())) return;
            HeapObject* target = child.heap();
            if (marked.count(target) != 0 && surviving.insert(target).second) queue.push_back(target);
        });
    }
    std::unordered_map<HandleBoxObject*, std::size_t> dying_handles;
    const auto count_handle = [&](const Value& value) {
        if (!value.is(Kind::Handle) || !value.boxed_handle()) return;
        ++dying_handles[static_cast<HandleBoxObject*>(value.heap())];
    };
    for (const Value* root : unique_roots) count_handle(*root);
    for (HeapObject* object : marked)
        if (surviving.count(object) == 0) for_each_container_value(object, count_handle);
    for (const auto& entry : dying_handles)
        if (entry.first->refcount == entry.second)
            natives::abandon_file_on_unwind(
                handle_table_, handle_context_,
                Value::handle(entry.first->handle_kind, entry.first->id, entry.first->generation), true);
}

void Vm::close_handle_runtime(VmResult& result, bool on_error) {
    if (!handle_context_open_) return;
    // CP19 x CP23 R3/R4 integration: R3's cold-worker exemption (a worker
    // table that never created a resource keeps its CPU permit) with CP19's
    // on_error close mode.
    std::optional<ParallelBlock> blocked;
    if (!options_.current_task || handle_table_.stats().created != 0)
        blocked.emplace(ParallelWaitKind::Cleanup, options_.current_task ? options_.current_task->spawn_offset : 0u);
    const handles::CloseReport close = handle_table_.close_context(handle_context_, on_error);
    handle_context_open_ = false;
    // CP17 x CP18: a cleanup report lost to an allocation failure (a dying
    // box cannot throw) fails the run as the allocation failure it was, never
    // as a run that silently lost a leak report.
    if (handle_table_.reports_lost()) throw std::bad_alloc();
    if (result.reason == StopReason::None && close.cleanup_failed()) {
        result.reason = StopReason::Error;
        result.message = close.failures.front().message;
        result.code = close.failures.front().code;
        left_open_summary(close, result);
    }
}

// CP17 rework (F3): every managed file still open at the end is counted in
// one message, as legacy does (Parser::finalize_script_resources): "managed
// file left open (N files): PATH" when N > 1. Which file is named is not part
// of the contract (legacy names the first of its std::unordered_map, which on
// libstdc++ is usually the most recently created); the VM names its most
// recently created left-open file.
void Vm::left_open_summary(const handles::CloseReport& close, VmResult& result) {
    static constexpr std::string_view kPrefix = "managed file left open: ";
    const auto left_open = [](const handles::CleanupFailure& f) {
        return f.kind == HandleKind::File && std::string_view(f.message).substr(0, kPrefix.size()) == kPrefix;
    };
    if (!left_open(close.failures.front())) return;
    std::size_t count = 0;
    const handles::CleanupFailure* newest = nullptr;
    for (const auto& f : close.failures) {
        if (!left_open(f)) continue;
        ++count;
        if (newest == nullptr || f.sequence > newest->sequence) newest = &f;
    }
    if (count < 2) return;
    result.message = "managed file left open (" + std::to_string(count) + " files): " +
                     newest->message.substr(kPrefix.size());
    result.code = newest->code;
}

} // namespace nift::rt
