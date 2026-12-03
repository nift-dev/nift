#include "rt/vm_coro_session.h"

#include "rt/vm_coro.h"

#include "HostTrace.h"
#include "rt/cell.h"
#include "rt/heap_account.h"

#include <utility>

// rt-lint: cold-file persistent session coroutine lifecycle, once per session input or close

namespace nift::rt {

bool Vm::run_start(Value*& R, const Value*& K, const Proto*& proto, std::size_t& base, const Instr*& pc,
                   Fault& fault, VmResult& result) {
    if (coro_ && coro_->draining) {
        // A session close resumes the parked tasks instead of re-running the
        // last input's main code.
        const int step = Coro::next(*this, R, K, proto, base, pc, fault);
        if (step == 1) return true;
        if (step == 0) {
            if (proto != nullptr) error_result(result, fault, proto, pc);
            else { result.reason = fault.reason; result.message = fault.message; result.code = fault.code; }
        }
        return false;
    }
    proto = protos_.front();
    if (!reserve_registers(proto->nregs + 1u)) {
        result.reason = StopReason::Internal;
        result.message = "register stack budget exceeded";
        return false;
    }
    R = stack_.data(); K = proto->constants.data(); pc = proto->code.data();
    return true;
}

// A session reuses one scheduler across inputs. The linked protos and their
// slots change with each compiled unit; task records keep their Proto* and a
// shared owner, so the mapping is rebuilt for new spawns only.
void Vm::Coro::session_sync(Vm& vm) {
    Coro& coro = *vm.coro_;
    coro.proto_index.clear();
    for (std::size_t p = 0; p < vm.protos_.size(); ++p)
        if (vm.protos_[p]) coro.proto_index.emplace(vm.protos_[p], static_cast<std::uint32_t>(p));
    coro.globals = vm.session_globals_ ? vm.session_globals_->size() : vm.protos_.front()->nregs;
    build_snapshot(coro, vm.protos_);
}

void Vm::Coro::session_begin(Vm& vm, const Proto* main) {
    Coro& coro = *vm.coro_;
    Task& task = coro.tasks.front();
    // Preserve the live children of earlier inputs, but reset this input's
    // main execution state (a previous normal end already released it).
    if (!task.stack.empty()) std::vector<Value>().swap(task.stack);
    if (!task.frames.empty()) std::vector<Frame>().swap(task.frames);
    if (!task.handlers.empty()) std::vector<Handler>().swap(task.handlers);
    task.ready.assign(vm.global_ready_.size(), 0);
    task.function = Value();
    task.closure = nullptr;
    task.owner = main->session_owner.lock();
    task.proto = main;
    task.base = 0;
    task.pc = main->code.data();
    task.next_frame_check = kLegacyMaxDepth < vm.options_.max_frames ? kLegacyMaxDepth : vm.options_.max_frames;
    task.state = State::Running;
    task.body_done = task.failed = false;
    task.parent = kNoTask;
    task.sleep_resumed = false;
    task.awaiting = nullptr;
    auto* future = new FutureObject();  // main's internal accounting/cancellation identity
    future->task_state = make_task_state();
    attach_wake(vm, 0, future->task_state);
    task.future = Value::adopt(future);
    if (coro.trace) task.label = nift::trace::detail::context();
    coro.current = 0;
    coro.session_pump = false;
    coro.draining = false;
    // Start the new input with its own register frame; the session namespace
    // remains the main task's global window.
    vm.stack_.assign(main->nregs + 1u, Value());
    vm.frames_.clear();
    vm.handlers_.clear();
    vm.closure_ = nullptr;
    vm.next_frame_check_ = task.next_frame_check;
    vm.options_.session_globals = vm.session_globals_;
    task.stack.clear();
    task.frames.clear();
    task.handlers.clear();
    task.ready.assign(vm.global_ready_.size(), 0);
    for (std::size_t k = 0; k < vm.global_ready_.size(); ++k) task.ready[k] = vm.global_ready_[k];
}

void Vm::session_begin_coroutines(const Proto* main) {
    if (!options_.session_globals) return;
    // A session is cooperative and persistent: independent of the
    // process-wide parallel worker pool (CP23's parallel path stays for the
    // non-session contract).
    options_.parallel.reset();
    if (!coro_) coro_init();
    Coro::session_sync(*this);
    Coro::session_begin(*this, main);
}

// Session close: start the parked tasks again and drain every timer/future to
// completion. Cancellation cancels the remaining descendants first.
VmResult Vm::session_finish_coroutines(std::string& output) {
    if (!coro_ || !options_.session_globals) return {};
    Coro& coro = *coro_;
    coro.tasks.front().body_done = true;
    if (coro.tasks.front().state == Coro::State::Running) coro.tasks.front().state = Coro::State::Finishing;
    coro.session_pump = false;
    coro.draining = true;
    options_.session_globals = session_globals_;
    return run(output);
}

}  // namespace nift::rt
