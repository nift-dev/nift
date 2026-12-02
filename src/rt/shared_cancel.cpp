#include "rt/shared_cancel.h"

#include "rt/future.h"
#include "rt/parallel_task.h"
#include "rt/shared_state_internal.h"
#include "rt/task_state.h"

namespace nift::rt {

using namespace shared_detail;

bool shared_cancel(const Value& task_value, SharedOpError& error) {
    FutureObject* future = future_of(task_value);
    if (future == nullptr) {
        fail(error, "runtime.invalid_argument", "cancel: expected a task handle");
        return false;
    }
    // R11: a local cooperative future and a parallel record share one
    // cancellation facade. A completed task accepts cancel() as a no-op.
    if (future->task_state) {
        const bool wake = task_state_request_cancel(future->task_state);
        if (!wake) return true;
        if (const std::shared_ptr<ParallelTaskRecord> record = future->parallel) {
            record->cv.notify_all();
            notify_parallel_wait_states(record);
            notify_shared_cancellation();
        } else {
            task_state_wake(future->task_state);
        }
        return true;
    }
    if (!future->parallel) {
        fail(error, "runtime.invalid_argument", "cancel: expected a task handle");
        return false;
    }
    const std::shared_ptr<ParallelTaskRecord> record = future->parallel;
    bool wake = false;
    {
        std::lock_guard<std::mutex> lock(record->mutex);
        if (record->state == ParallelTaskState::Pending &&
            !record->completion_started && !record->cancelled) {
            record->cancelled = true;
            wake = true;
        }
    }
    if (wake) {
        record->cv.notify_all();
        notify_parallel_wait_states(record);
        notify_shared_cancellation();
    }
    return true;
}

}  // namespace nift::rt
