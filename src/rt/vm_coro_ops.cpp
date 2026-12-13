#include "rt/vm_coro_ops.h"

#include "HostTrace.h"
#include "rt/aggregate.h"
#include "rt/cell.h"
#include "rt/copy_graph.h"
#include "rt/error.h"
#include "rt/heap.h"
#include "rt/heap_account.h"
#include "rt/native.h"
#include "rt/natives/builtin.h"
#include "rt/number.h"
#include "rt/shared_state.h"
#include "rt/string.h"
#include "rt/vm_coro.h"

#include <chrono>
#include <limits>
#include <utility>
#include <vector>

// rt-lint: cold-file coroutine opcodes: spawn, await, sleep, safepoints (off the arithmetic hot path)

namespace nift::rt {

namespace {

using Clock = std::chrono::steady_clock;

Clock::time_point deadline_after(std::int64_t milliseconds) {
    const Clock::time_point now = Clock::now();
    const auto room = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::time_point::max() - now).count();
    if (milliseconds >= room) return Clock::time_point::max();
    return now + std::chrono::milliseconds(milliseconds);
}

}  // namespace

bool Vm::Coro::spawn(Vm& vm, const Instr& in, const Proto* callee, const Value& function, Value* R, Fault& fault,
                     bool thread) {
    if (!vm.options_.cooperative_tasks && vm.options_.parallel)
        return spawn_parallel(vm, in, callee, function, R, fault, thread);
    Coro& coro = *vm.coro_;
    const std::uint16_t argc = static_cast<std::uint16_t>(in.c & 0x7fffu);
    const auto index = coro.proto_index.find(callee);
    if (index == coro.proto_index.end()) return internal(fault, "spawn proto");
    // D-NEXT-refsem #5 (D7): the task receives the arguments and the globals
    // it reads as ONE alias-preserving graph copy made here, at creation (the
    // parallel path's seed: arguments aliased before the call alias one copy
    // in the task, and nothing the task holds is reachable from the caller).
    // Made before any task state exists: a budget stop or a failed
    // allocation leaves the scheduler unchanged. Callables and handles keep
    // their identity (the existing handle restrictions stay in force).
    std::vector<Value> seeds;
    // In a persistent session, main reads the live namespace cells while a
    // task reads its own snapshot registers. Unwrap a copied cell's value so
    // the spawn gives the task a private cell (never the session's own).
    const bool from_session = vm.options_.session_globals != nullptr;
    const bool session = vm.session_globals_ != nullptr;
    std::vector<std::int64_t> cell_types;
    const std::vector<std::uint16_t>& globals = coro.snapshot[index->second];
    seeds.reserve(argc + globals.size());
    cell_types.assign(argc + globals.size(), -1);
    for (std::uint16_t k = 0; k < argc; ++k) seeds.push_back(R[in.a + k]);
    for (std::size_t k = 0; k < globals.size(); ++k) {
        const std::uint16_t slot = globals[k];
        Value value = from_session && vm.session_globals_ && slot < vm.session_globals_->size()
                          ? vm.session_globals_->at(slot)
                          : (slot < vm.stack_.size() ? vm.stack_[slot] : Value());
        if (session && is_cell(value)) {
            cell_types[argc + k] = cell_binding_type(*cell_of(value));
            value = cell_load(value);
        }
        seeds.push_back(std::move(value));
    }
    bool shared = false;
    // B2: an array or object is a reference too (copied, like a collection).
    for (const Value& seed : seeds)
        shared = shared || seed.is(Kind::Array) || seed.is(Kind::Object) || may_contain_identity(seed);
#if defined(NIFT_REFSEM_MUTANT) && NIFT_REFSEM_MUTANT == 12
    shared = false;  // R12: cooperative tasks share the caller's references (no copy at spawn)
#endif
    if (shared) {
        std::vector<Value> copies(seeds.size());
        if (deep_copy_tuple(seeds.data(), seeds.size(), copies.data(), vm.heap_limit_, true) != CopyStatus::Ok)
            return raise(fault, StopReason::Internal, "memory budget exceeded");
        seeds.swap(copies);
    }
    for (std::size_t k = 0; k < seeds.size(); ++k)
        if (cell_types[k] != -1) seeds[k] = make_cell(std::move(seeds[k]), cell_types[k]);
    std::uint32_t id = 0;
    if (!coro.free_ids.empty()) {
        id = coro.free_ids.back();
        coro.free_ids.pop_back();
    } else {
        id = static_cast<std::uint32_t>(coro.tasks.size());
        coro.tasks.emplace_back();
    }
    Task& task = coro.tasks[id];
    const std::size_t g = coro.globals;
    task.stack.assign(std::max<std::size_t>(g + callee->nregs + 1u, g + 2u * argc + 1u), Value());
    task.ready.assign(vm.global_ready_.size(), 0);
    for (std::size_t k = 0; k < globals.size(); ++k) {
        const std::uint16_t slot = globals[k];
        // The task stack is the destination: in a persistent session it is
        // sized by the session global window, which may be wider than main's
        // current register stack.
        if (slot < task.stack.size()) task.stack[slot] = std::move(seeds[argc + k]);
        if (slot < task.ready.size()) task.ready[slot] = vm.global_ready_[slot];
    }
    for (std::uint16_t k = 0; k < argc; ++k) {
        task.stack[g + k] = std::move(seeds[k]);
        // A spawned callee has no caller-written textual type operands: its
        // parameter type registers start untyped (-1), so BindType follows the
        // reached values instead of the null default.
        if (g + argc + k < task.stack.size()) task.stack[g + argc + k] = Value::integer(-1);
        R[in.a + k] = Value();
    }
    task.frames.assign(1, Frame{&coro.trampoline.code[1], g, &coro.trampoline, nullptr, false});
    task.handlers.clear();
    task.function = function;
    task.closure = function.is(Kind::Function) ? function.heap_as<FunctionObject>() : nullptr;
    task.owner = callee->session_owner.lock();
    task.proto = callee;
    task.base = g;
    task.pc = callee->code.data();
    task.next_frame_check = kLegacyMaxDepth < vm.options_.max_frames ? kLegacyMaxDepth : vm.options_.max_frames;
    task.state = State::Ready;
    task.body_done = task.failed = false;
    task.parent = coro.current;
    task.children = 0;
    ++coro.tasks[coro.current].children;
    auto* future = new FutureObject();
    future->thread = thread;
    const std::shared_ptr<TaskState> state = make_task_state();
    future->task_state = state;
    task_state_set_wake(state, [vm_ptr = &vm, id, raw = state.get()] {
        Coro::wake_task(*vm_ptr, id, raw);
    });
    heap_retally(future);
    task.future = Value::adopt(future);
    if (coro.trace) task.label = nift::trace::child_label(thread ? "thread" : "async");
    coro.run_queue.push_back(id);
    ++coro.spawned;
    if (++coro.live > coro.live_peak) coro.live_peak = coro.live;
    charge(task, true);
    R[in.a] = task.future;
    return vm.memory_ok(fault);
}

// `await R[b]` (c = 0) or a thread's `join()` (c = 1): a value at once, the
// original Error re-raised (CP13B A2), or a fatal failure reported at the
// task's position with legacy's `future: ` / `thread: `.
int Vm::Coro::await(Vm& vm, const Instr& in, Value*& R, const Value*& K, const Proto*& proto, std::size_t& base,
                    const Instr*& pc, Fault& fault) {
    Coro& coro = *vm.coro_;
    FutureObject* future = future_of(R[in.b]);
    const bool join = in.c == 1;
    if (future != nullptr && future->thread != join && join) return internal(fault, "join receiver") ? 1 : 0;
#if NIFT_CORO_MUTANT == 11
    if (future == nullptr)  // M11: `await` accepts a thread handle
#else
    if (future == nullptr || future->thread != join)
#endif
        return raise(fault, StopReason::Error, "await: expected future") ? 1 : 0;
    if (future->parallel)
        return coro.await_parallel(vm, in, R, K, proto, base, pc, fault, future, join);
    if (vm.cancellation_requested()) {
        vm.raise_cancelled(fault, proto, proto->offsets[static_cast<std::size_t>(pc - proto->code.data())]);
        return 0;
    }
    if (future->state == FutureState::Pending) {
        future->waiters.push_back(coro.current);
        coro.tasks[coro.current].awaiting = future;
        heap_retally(future);
        coro.tasks[coro.current].state = State::Waiting;
        save(vm, proto, base, pc);  // resumes at this Await, which then finds it complete
        return next(vm, R, K, proto, base, pc, fault);
    }
    if (future->state == FutureState::Done) {
#if NIFT_CORO_MUTANT == 5
        Value value = coro.last_result;  // M5: the result of the wrong (last completed) future
#else
        Value value = future->result;
#endif
        R[in.a] = std::move(value);
        ++pc;
        return 1;
    }
    const FutureFailure& failure = future->failure;
    if (failure.catchable && future->error.is(Kind::Error)) {
        fault.reason = StopReason::Error;
        fault.error = future->error;
        fault.message = failure.message;
        fault.code = failure.code;
        fault.catchable = true;
#if NIFT_CORO_MUTANT == 8
        SourceOrigin origin;  // M8: the Error re-stamped with the await site
        if (vm.origin_at(proto, proto->offsets[static_cast<std::size_t>(pc - proto->code.data())], origin, fault))
            fault.error = clone_error_with_origin(fault.error, origin);
#endif
        return 0;
    }
    raise(fault, StopReason::Error, (join ? "thread: " : "future: ") + failure.message);
    fault.code = failure.code;
    coro.pending_report = true;
    coro.report_offset = failure.offset;
    return 0;
}

// `sleep(ms)` in a coroutine unit: the CP16 native validates the duration and
// traces the Host op (called with 0 ms when the duration is valid), then the
// task suspends until its deadline. sleep(0) does not yield (as legacy).
int Vm::Coro::sleep(Vm& vm, const Instr& in, Value*& R, const Value*& K, const Proto*& proto, std::size_t& base,
                    const Instr*& pc, Fault& fault) {
    Coro& coro = *vm.coro_;
    Task& current = coro.tasks[coro.current];
    if (current.sleep_resumed) {
        current.sleep_resumed = false;
        // Observe cancellation at the resume point when a handler can catch
        // it. Without one, leave the request pending: an original script Error
        // after sleep still wins, and normal completion settles as cancelled.
        if (!vm.handlers_.empty() && vm.cancellation_requested()) {
            vm.raise_cancelled(fault, proto, proto->offsets[static_cast<std::size_t>(pc - proto->code.data())]);
            return 0;
        }
        ++pc;
        return 1;
    }
    std::int64_t milliseconds = 0;
    const bool valid = number_to_i64(R[in.a], milliseconds) && milliseconds >= 0;
    if (valid) R[in.a] = Value::integer(0);
    if (!vm.builtin(in, proto, R, fault)) return 0;
    if (!valid || milliseconds == 0) {
        ++pc;
        return 1;
    }
    Task& task = coro.tasks[coro.current];
    task.state = State::Sleeping;
    task.sleep_resumed = true;
    task.sleep_seq = ++coro.timer_seq;
    coro.timers.push(Timer{deadline_after(milliseconds), task.sleep_seq, coro.current});
    save(vm, proto, base, pc);  // resume at Sleep: check cancellation, then advance
    return next(vm, R, K, proto, base, pc, fault);
}

// A loop back-edge safepoint: every kCoroSlice of them, due timers are
// polled and, when another task is ready, the running one goes to the back
// of the run queue.
int Vm::Coro::yield(Vm& vm, Value*& R, const Value*& K, const Proto*& proto, std::size_t& base,
                    const Instr*& pc, Fault& fault) {
    if (vm.cancellation_requested()) {
        vm.raise_cancelled(fault, proto, proto->offsets[static_cast<std::size_t>(pc - proto->code.data())]);
        return 0;
    }
    Coro& coro = *vm.coro_;
    ++pc;
    if (--coro.budget != 0) return 1;
    coro.budget = kCoroSlice;
#if NIFT_CORO_MUTANT == 10
    return 1;  // M10: no preemption
#endif
    if (!coro.timers.empty()) fire_due(coro, Clock::now());
    if (coro.run_queue.empty()) return 1;
    if (vm.global_taken_ != 0) return internal(fault, "global taken at a safepoint") ? 1 : 0;
    coro.tasks[coro.current].state = State::Ready;
    coro.run_queue.push_back(coro.current);
    ++coro.preemptions;
    save(vm, proto, base, pc);
    return next(vm, R, K, proto, base, pc, fault);
}

// The trampoline's TaskEnd: R[0] is the task's return value.
int Vm::Coro::task_end(Vm& vm, Value*& R, const Value*& K, const Proto*& proto, std::size_t& base,
                       const Instr*& pc, Fault& fault) {
    Coro& coro = *vm.coro_;
    const std::uint32_t id = coro.current;
    if (id == 0 || vm.global_taken_ != 0) return internal(fault, "task end") ? 1 : 0;
    FutureObject* future = future_of(coro.tasks[id].future);
    if (future == nullptr) return internal(fault, "task future") ? 1 : 0;
    if (future->task_state && task_state_take_cancelled(future->task_state)) {
        Value error;
        std::string why;
        const bool catchable =
            make_system_error("runtime.cancelled", "task cancelled", SourceOrigin{}, error, why);
        future->failure.message = "task cancelled";
        future->failure.code = "runtime.cancelled";
        future->failure.catchable = catchable;
        future->error = catchable ? std::move(error) : Value();
        coro.tasks[id].failed = true;
        cancel_descendants(vm, id);
    } else {
        future->result = std::move(R[0]);
    }
#if NIFT_CORO_MUTANT == 5
    coro.last_result = future->result;
#endif
#if NIFT_CORO_MUTANT == 6
    Task& main = coro.tasks.front();  // M6: the task's global writes reach main
    for (std::uint16_t slot : coro.snapshot[coro.proto_index[coro.tasks[id].proto]])
        if (slot < main.stack.size() && slot < vm.stack_.size()) main.stack[slot] = vm.stack_[slot];
#endif
    save(vm, proto, base, pc);
    end_body(vm, id);
    return next(vm, R, K, proto, base, pc, fault);
}


int Vm::coro_pre_native(const Instr& in, const Proto*& proto, Value*& R, const Value*& K, std::size_t& base,
                        const Instr*& pc, Fault& fault) {
    if (!coro_ || options_.current_task || !options_.cooperative_tasks) return -1;
    if (in.op != OpCode::CallNative || in.b < kFirstBuiltin) return -1;
    const auto id = static_cast<natives::BuiltinId>(in.b - kFirstBuiltin);
    if (id != natives::BuiltinId::MutexLock) return -1;
    Coro& coro = *coro_;
    if (cancellation_requested()) {
        raise_cancelled(fault, proto, proto->offsets[static_cast<std::size_t>(pc - proto->code.data())]);
        return 0;
    }
    bool locked = false;
    std::uint64_t owner = 0;
    SharedOpError failure;
    if (!shared_mutex_owner(R[in.a], locked, owner, failure)) return -1;
    if (!locked) return -1;
    const std::shared_ptr<TaskState> state = current_task_state();
    if (!state || owner == state->identity) return -1;  // recursive lock: the native reports it
    std::uint32_t owner_task = kNoTask;
    for (std::uint32_t at = 0; at < coro.tasks.size(); ++at) {
        const Coro::Task& task = coro.tasks[at];
        if (task.state == Coro::State::Free || task.body_done) continue;
        const FutureObject* future = future_of(task.future);
        if (future != nullptr && future->task_state && future->task_state->identity == owner) {
            owner_task = at;
            break;
        }
    }
    if (owner_task == kNoTask) return -1;  // external owner: the ordinary blocking wait is correct
    if (!shared_mutex_add_local_waiter(R[in.a], state)) return -1;
    Coro::Task& task = coro.tasks[coro.current];
    task.mutex_wait_id = R[in.a].is(Kind::Handle) ? R[in.a].handle_id() : 0;
    task.mutex_wait_token = state->identity;
    task.state = Coro::State::Waiting;
    Coro::save(*this, proto, base, pc);
    return Coro::next(*this, R, K, proto, base, pc, fault);
}

}  // namespace nift::rt
