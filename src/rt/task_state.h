#pragma once
// R11: the neutral task identity and cancellation state shared by a
// cooperative Coro::Task's FutureObject and a parallel ParallelTaskRecord.
//
// Identity is process-unique and stable for the whole life of the task handle
// (it is never a reused address or task slot). Cancellation stays cooperative:
// a request only sets a flag; the task observes it at a safe point and the
// operation raises a catchable runtime.cancelled Error. A completed task
// rejects a later request, which is a successful no-op like CP23's cancel().
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>

namespace nift::rt {

struct ParallelTaskRecord;

struct TaskState {
    explicit TaskState(std::uint64_t id) : identity(id) {}
    TaskState(const TaskState&) = delete;
    TaskState& operator=(const TaskState&) = delete;

    const std::uint64_t identity;
    // A parallel record is the authority for its own cancellation/completion
    // race (record->mutex). A local cooperative task keeps the state here.
    std::weak_ptr<ParallelTaskRecord> parallel;
    mutable std::mutex mutex;
    bool cancelled = false;
    bool terminal = false;
    // Installed only by a cooperative scheduler. It resumes the owning task
    // when cancellation or a shared wait becomes ready; absent for parallel
    // records (their wait states are notified by the record).
    std::function<void()> wake;
};

// The process-wide identity counter shared by local tasks and parallel records.
std::atomic<std::uint64_t>& global_task_identity_counter();
std::shared_ptr<TaskState> make_task_state();
std::shared_ptr<TaskState> make_task_state_with_identity(std::uint64_t id);

// Returns the record's shared state, creating it with the record's already
// assigned identity (parallel_task_identity) when absent.
std::shared_ptr<TaskState> ensure_parallel_task_state(const std::shared_ptr<ParallelTaskRecord>& record);

bool task_state_cancelled(const std::shared_ptr<TaskState>& state);
bool task_state_take_cancelled(const std::shared_ptr<TaskState>& state);
// Requests cancellation; true only when this call newly made the request.
bool task_state_request_cancel(const std::shared_ptr<TaskState>& state);
void task_state_mark_terminal(const std::shared_ptr<TaskState>& state);
void task_state_set_wake(const std::shared_ptr<TaskState>& state, std::function<void()> wake);
void task_state_clear_wake(const std::shared_ptr<TaskState>& state);
// Resumes a local task (no-op once terminal). Parallel records notify their
// registered wait states instead.
void task_state_wake(const std::shared_ptr<TaskState>& state);

}  // namespace nift::rt
