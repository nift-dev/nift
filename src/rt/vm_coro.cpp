#include "rt/vm_coro.h"

#include "HostTrace.h"
#include "rt/heap_account.h"
#include "rt/parallel_task.h"
#include "rt/shared_state.h"
#include "rt/task_state.h"

#include <algorithm>
#include <utility>

// rt-lint: cold-file coroutine scheduling, once per task switch (not per instruction)

namespace nift::rt {

void Vm::CoroDelete::operator()(Coro* coro) const noexcept { delete coro; }

std::size_t Vm::Coro::storage_bytes(const Task& task) noexcept {
    return task.stack.capacity() * sizeof(Value) + task.frames.capacity() * sizeof(Frame) +
           task.handlers.capacity() * sizeof(Handler) + task.ready.capacity() + task.label.capacity();
}

void Vm::Coro::charge(Task& task, bool suspended) noexcept {
    FutureObject* future = future_of(task.future);
    if (future == nullptr) return;
    future->task_bytes = suspended ? storage_bytes(task) : 0;
    heap_retally(future);
}

void Vm::Coro::clear_mutex_wait(Task& task) noexcept {
    if (task.mutex_wait_id != 0) {
        shared_mutex_remove_local_waiter(task.mutex_wait_id, task.mutex_wait_token);
        task.mutex_wait_id = 0;
        task.mutex_wait_token = 0;
    }
    task.awaiting = nullptr;
}

void Vm::Coro::release(Task& task) noexcept {
    clear_mutex_wait(task);
    task.sleep_resumed = false;
    task.parallel_await.reset();
    std::vector<Value>().swap(task.stack);
    std::vector<std::uint8_t>().swap(task.ready);
    std::vector<Frame>().swap(task.frames);
    std::vector<Handler>().swap(task.handlers);
    task.function = Value();
    task.closure = nullptr;
    task.owner.reset();
    charge(task, false);
}

void Vm::coro_init() {
    coro_.reset(new Coro());
    Coro& coro = *coro_;
    coro.globals = protos_.front()->nregs;
    coro.trampoline.name = "<task>";
    coro.trampoline.nregs = 1;
    coro.trampoline.code = {Instr{OpCode::Nop, 0, 0, 0, 0}, Instr{OpCode::TaskEnd, 0, 0, 0, 0}};
    coro.trampoline.offsets = {0, 0};
    coro.trampoline.notes = {0, 0};
    coro.parallel = options_.parallel;
    coro.parallel_wait = options_.parallel_wait ? options_.parallel_wait : std::make_shared<ParallelWait>();
    if (coro.parallel) {
        coro.parallel_map = options_.transfer_map;
        if (!coro.parallel_map) coro.parallel_map = std::make_shared<ProgramTransferMap>(program_);
        transfer_map_owner_ = coro.parallel_map;
        transfer_map_ = transfer_map_owner_.get();
        coro.program_owner = options_.program_keepalive;
        if (!coro.program_owner)
            coro.program_owner = std::shared_ptr<const Program>(&program_, [](const Program*) {});
    }
    coro.trace = nift::trace::enabled();
    Coro::Task main;
    main.state = Coro::State::Running;
    auto* future = new FutureObject();  // internal: carries main's storage while it is suspended
    future->task_state = make_task_state();
    Coro::attach_wake(*this, 0, future->task_state);
    heap_retally(future);
    main.future = Value::adopt(future);
    if (coro.trace) main.label = nift::trace::detail::context();
    coro.tasks.push_back(std::move(main));
    for (std::size_t p = 0; p < protos_.size(); ++p)
        coro.proto_index.emplace(protos_[p], static_cast<std::uint32_t>(p));
    Coro::build_snapshot(coro, protos_);
}

namespace {

void add_slot(std::vector<std::uint16_t>& slots, std::uint16_t slot) {
    if (std::find(slots.begin(), slots.end(), slot) == slots.end()) slots.push_back(slot);
}

}  // namespace

// The global slots a task of a proto can reach (an async proto, or a thread's
// function): the slots read or
// written by every proto reachable from it through Call, Spawn, Closure and
// LoadFunction; a proto that calls a value (CallValue, CallValueAny,
// CollectionCall) can reach every proto that is ever made a function value.
void Vm::Coro::build_snapshot(Coro& coro, const std::vector<const Proto*>& protos) {
    const std::size_t n = protos.size();
    std::vector<std::vector<std::uint16_t>> direct(n);
    std::vector<std::vector<std::uint32_t>> edges(n);
    std::vector<bool> dynamic(n, false);
    std::vector<std::uint32_t> values;  // protos made function values anywhere
    for (std::size_t p = 0; p < n; ++p) {
        if (protos[p] == nullptr) continue;
        for (const Instr& in : protos[p]->code) {
            switch (in.op) {
                case OpCode::GetGlobal: case OpCode::GetGlobalChecked: add_slot(direct[p], in.b); break;
                case OpCode::SetGlobal: case OpCode::MarkGlobal: case OpCode::CheckGlobal:
                    add_slot(direct[p], in.a);
                    break;
                case OpCode::CollectionSort: if (in.c & 0x10) add_slot(direct[p], in.b); break;
                case OpCode::Call: case OpCode::Spawn: edges[p].push_back(in.b); break;
                case OpCode::Closure: case OpCode::LoadFunction:
                    edges[p].push_back(in.b);
                    values.push_back(in.b);
                    break;
                case OpCode::CallValue: case OpCode::CallValueAny: case OpCode::CollectionCall:
                    dynamic[p] = true;
                    break;
                default: break;
            }
        }
    }
    coro.snapshot.assign(n, {});
    for (std::size_t root = 1; root < n; ++root) {
        std::vector<bool> seen(n, false);
        std::vector<std::uint32_t> work{static_cast<std::uint32_t>(root)};
        bool widened = false;
        std::vector<std::uint16_t>& slots = coro.snapshot[root];
        while (!work.empty()) {
            const std::uint32_t p = work.back();
            work.pop_back();
            if (p >= n || seen[p] || protos[p] == nullptr) continue;
            seen[p] = true;
            for (std::uint16_t slot : direct[p]) add_slot(slots, slot);
            for (std::uint32_t q : edges[p]) work.push_back(q);
            if (dynamic[p] && !widened) {
                widened = true;
                for (std::uint32_t q : values) work.push_back(q);
            }
        }
        std::sort(slots.begin(), slots.end());
    }
}

void Vm::Coro::save(Vm& vm, const Proto* proto, std::size_t base, const Instr* pc) {
    Coro& coro = *vm.coro_;
    Task& task = coro.tasks[coro.current];
    task.proto = proto;
    task.base = base;
    task.pc = pc;
    task.closure = vm.closure_;
    task.next_frame_check = vm.next_frame_check_;
    task.stack.swap(vm.stack_);
    task.frames.swap(vm.frames_);
    task.handlers.swap(vm.handlers_);
    task.ready.swap(vm.global_ready_);
    charge(task, true);
}

void Vm::Coro::load(Vm& vm, std::uint32_t id, Value*& R, const Value*& K, const Proto*& proto, std::size_t& base,
                    const Instr*& pc) {
    Coro& coro = *vm.coro_;
    Task& task = coro.tasks[id];
    clear_mutex_wait(task);
    charge(task, false);
    coro.current = id;
    task.state = State::Running;
    vm.stack_.swap(task.stack);
    vm.frames_.swap(task.frames);
    vm.handlers_.swap(task.handlers);
    vm.global_ready_.swap(task.ready);
    vm.closure_ = task.closure;
    vm.next_frame_check_ = task.next_frame_check;
    // A session's main task reads the live namespace; every task it spawns
    // runs on its own snapshot in its register stack.
    if (vm.session_globals_) vm.options_.session_globals = id == 0 ? vm.session_globals_ : nullptr;
    proto = task.proto;
    base = task.base;
    pc = task.pc;
    R = vm.stack_.data() + base;
    K = proto->constants.data();
    if (coro.trace) nift::trace::detail::context() = task.label;
    ++coro.switches;
    vm.update_heap_limit();
}

void Vm::Coro::fire_due(Coro& coro, Clock::time_point now) {
#if NIFT_CORO_MUTANT == 3
    now += std::chrono::milliseconds(150);  // M3: timers fire early
#endif
    while (!coro.timers.empty() && coro.timers.top().at <= now) {
        const std::uint32_t id = coro.timers.top().task;
        const std::uint64_t seq = coro.timers.top().seq;
        coro.timers.pop();
        if (coro.tasks[id].state != State::Sleeping || coro.tasks[id].sleep_seq != seq) continue;
        coro.tasks[id].state = State::Ready;
        coro.run_queue.push_back(id);
#if NIFT_CORO_MUTANT == 2
        coro.run_queue.push_back(id);  // M2: double resume
#endif
        ++coro.wakeups;
    }
}

int Vm::Coro::next(Vm& vm, Value*& R, const Value*& K, const Proto*& proto, std::size_t& base, const Instr*& pc,
                   Fault& fault) {
    Coro& coro = *vm.coro_;
    for (;;) {
        const std::uint64_t observed = coro.parallel_wait ? coro.parallel_wait->snapshot_generation() : 0;
        if (!coro.reap_parallel(vm, fault)) return 0;
        coro.reap_foreign(vm);
        coro.flush_parallel_outputs(vm);
        while (!coro.run_queue.empty()) {
            const std::uint32_t id = coro.run_queue.front();
            coro.run_queue.pop_front();
#if NIFT_CORO_MUTANT != 2
            if (coro.tasks[id].state != State::Ready) continue;  // a stale entry (never resumed twice)
#endif
            load(vm, id, R, K, proto, base, pc);
            return 1;
        }
        // A session input ends when its main task ends and no task is ready;
        // suspended (sleeping/waiting) tasks stay parked for a later input.
        if (coro.session_pump) return 2;
        // A cancellation request wakes this task's own await/join so the
        // opcode can raise the catchable runtime.cancelled Error at its site.
        if ((coro.current != 0 || vm.options_.current_task) && vm.cancellation_requested() &&
            coro.tasks[coro.current].state == State::Waiting) {
            coro.tasks[coro.current].state = State::Ready;
            coro.run_queue.push_back(coro.current);
            continue;
        }
        const Task& main = coro.tasks.front();
        if (main.body_done && main.children == 0 && coro.parallel_live.empty() && coro.foreign_waits.empty()) {
            coro.flush_parallel_outputs(vm);
            return 2;
        }
        if (!coro.parallel_live.empty() || !coro.foreign_waits.empty()) {
            if (!coro.wait_parallel(vm, observed, fault)) {
                // Restore the suspended frame/handler/handle roots before
                // taking the ordinary VM fault path; never unwind C++ here.
                // Detach only this task's refused await before restoring
                // its roots. Other tasks and schedulers keep their leases;
                // final teardown separately releases any abandoned tasks.
                coro.clear_parallel_await(coro.current);
                if (!coro.tasks[coro.current].body_done)
                    load(vm, coro.current, R, K, proto, base, pc);
#if !(defined(NIFT_ASYNC_MEMORY_MUTANT) && NIFT_ASYNC_MEMORY_MUTANT == 9)  // test-only: no position
                else if (!coro.parallel_live.empty()) {  // C140a: waiting only for un-awaited children: at a spawn
                    const auto& child = *coro.parallel_live.front();
                    if (child.spawn_proto < vm.program_.protos.size() &&
                        child.spawn_instr < vm.program_.protos[child.spawn_proto]->code.size()) {
                        proto = vm.program_.protos[child.spawn_proto].get();
                        pc = proto->code.data() + child.spawn_instr;
                    }
                }
#endif
                return 0;
            }
            continue;
        }
        if (coro.timers.empty()) {
            // Unreachable by construction (a future only refers to an earlier
            // task, so waits form no cycle): an internal stop, never a hang.
            return raise(fault, StopReason::Internal, "coroutine deadlock") ? 1 : 0;
        }
#if NIFT_CORO_MUTANT == 3
        coro.wake->wait_until(coro.timers.top().at - std::chrono::milliseconds(150));  // M3: early wake-up
#else
        if (ParallelRuntime::help_timer(coro.timers.top().at)) {
            fire_due(coro, Clock::now());
            continue;
        }
        { ParallelBlock timer_wait(ParallelWaitKind::Timer); coro.wake->wait_until(coro.timers.top().at); }
#endif
        fire_due(coro, Clock::now());
    }
}

void Vm::Coro::publish(Coro& coro, Task& task) {
    FutureObject* future = future_of(task.future);
    if (future == nullptr) return;
    future->state = task.failed ? FutureState::Failed : FutureState::Done;
    if (future->task_state) task_state_mark_terminal(future->task_state);
#if NIFT_CORO_MUTANT == 1
    if (!future->waiters.empty()) future->waiters.pop_back();  // M1: a lost wakeup
#endif
    for (std::uint32_t waiter : future->waiters) {
        if (coro.tasks[waiter].state != State::Waiting) continue;
        if (coro.tasks[waiter].awaiting == future) coro.tasks[waiter].awaiting = nullptr;
        coro.tasks[waiter].state = State::Ready;
        coro.run_queue.push_back(waiter);
    }
    std::vector<std::uint32_t>().swap(future->waiters);
    heap_retally(future);
}

void Vm::Coro::attach_wake(Vm& vm, std::uint32_t id, const std::shared_ptr<TaskState>& state) {
    if (!state) return;
    task_state_set_wake(state, [vm_ptr = &vm, id, raw = state.get()] {
        Coro::wake_task(*vm_ptr, id, raw);
    });
}

void Vm::Coro::wake_task(Vm& vm, std::uint32_t id, const TaskState* self) {
    Coro& coro = *vm.coro_;
    if (id >= coro.tasks.size()) return;
    Task& task = coro.tasks[id];
    FutureObject* future = future_of(task.future);
    if (future == nullptr || future->task_state.get() != self) return;
    if (task.state == State::Free || task.body_done) return;
    if (task.state == State::Waiting) {
        if (FutureObject* awaited = task.awaiting) {
            auto& waiters = awaited->waiters;
            waiters.erase(std::remove(waiters.begin(), waiters.end(), id), waiters.end());
            task.awaiting = nullptr;
            heap_retally(awaited);
        }
        task.state = State::Ready;
        coro.run_queue.push_back(id);
    } else if (task.state == State::Sleeping) {
        task.state = State::Ready;
        coro.run_queue.push_back(id);
    }
}

void Vm::Coro::cancel_descendants(Vm& vm, std::uint32_t root) {
    Coro& coro = *vm.coro_;
    for (std::uint32_t id = 1; id < coro.tasks.size(); ++id) {
        if (id == root) continue;
        Task& task = coro.tasks[id];
        if (task.state == State::Free || task.body_done) continue;
        bool descendant = root == 0;
        for (std::uint32_t at = id; !descendant && at != kNoTask && at != 0; at = coro.tasks[at].parent)
            if (at == root) descendant = true;
        if (!descendant) continue;
        FutureObject* future = future_of(task.future);
        if (future == nullptr || !future->task_state) continue;
        if (task_state_request_cancel(future->task_state)) task_state_wake(future->task_state);
    }
}

void Vm::Coro::finish(Vm& vm, std::uint32_t id) {
    Coro& coro = *vm.coro_;
    for (std::uint32_t at = id; at != 0 && at != kNoTask;) {  // main (0) ends the run instead
        Task& task = coro.tasks[at];
        if (!task.body_done || task.children != 0 || task.state == State::Free) return;
        const std::uint32_t parent = task.parent;
        publish(coro, task);
        task.state = State::Free;
        task.future = Value();
        std::string().swap(task.label);
        coro.free_ids.push_back(at);
        --coro.live;
        ++coro.finished;
        if (parent == kNoTask) return;
        --coro.tasks[parent].children;
        at = parent;
    }
}

void Vm::Coro::end_body(Vm& vm, std::uint32_t id) {
    Coro& coro = *vm.coro_;
    Task& task = coro.tasks[id];
    coro.clear_parallel_await(id);
    task.body_done = true;
    task.state = State::Finishing;
#if NIFT_CORO_MUTANT == 4
    if (id != 0) {  // M4: a finished task's frames and registers are never released
        static std::vector<std::vector<Value>> leaked;
        leaked.push_back(std::move(task.stack));
    }
#endif
    release(task);
#if NIFT_CORO_MUTANT == 9
    if (id != 0) publish(coro, task);  // M9: the future completes before the task's children
#endif
    finish(vm, id);
}

}  // namespace nift::rt
