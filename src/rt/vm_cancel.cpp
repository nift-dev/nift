#include "rt/vm_cancel.h"

#include "rt/error.h"
#include "rt/future.h"
#include "rt/parallel_task.h"
#include "rt/shared_state.h"
#include "rt/task_state.h"
#include "rt/vm_coro.h"

#include <atomic>

namespace nift::rt {

std::shared_ptr<TaskState> Vm::current_task_state() const {
    if (options_.current_task) return options_.current_task->task_state;
    if (coro_ && coro_->current < coro_->tasks.size()) {
        FutureObject* future = future_of(coro_->tasks[coro_->current].future);
        if (future != nullptr) return future->task_state;
    }
    return {};
}

std::uint64_t Vm::current_task_identity() {
    if (const auto state = current_task_state()) return state->identity;
    if (options_.current_task) return parallel_task_identity(options_.current_task);
    if (!shared_owner_token_)
        shared_owner_token_ = global_task_identity_counter().fetch_add(1, std::memory_order_relaxed);
    return shared_owner_token_;
}

bool Vm::cancellation_requested() const {
    if (options_.current_task && !options_.current_task->task_state)
        return task_cancelled(options_.current_task);
    return task_state_cancelled(current_task_state());
}

bool Vm::raise_catchable(Fault& fault, std::string code, std::string message, const Proto* proto,
                         std::uint32_t offset) {
    fault.reason = StopReason::Error;
    fault.message = std::move(message);
    fault.code = std::move(code);
    fault.catchable = true;
    SourceOrigin origin;
    // CP19: a session Proto carries its own source map (origin_at takes the Proto).
    if (!origin_at(proto, offset, origin, fault)) {
        fault.catchable = false;
        fault.error = Value();
        return false;
    }
    Value error;
    std::string why;
    if (!make_system_error(fault.code, fault.message, origin, error, why)) {
        fault.catchable = false;
        fault.error = Value();
        return false;
    }
    fault.error = std::move(error);
    return false;
}

bool Vm::raise_cancelled(Fault& fault, const Proto* proto, std::uint32_t offset) {
    if (options_.current_task && !options_.current_task->task_state)
        take_task_cancelled(options_.current_task);
    else if (const auto state = current_task_state())
        task_state_take_cancelled(state);
    return raise_catchable(fault, "runtime.cancelled", "task: cancelled", proto, offset);
}

}  // namespace nift::rt
