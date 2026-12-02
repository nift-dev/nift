#include "rt/task_state.h"

#include "rt/parallel_task.h"

#include <utility>

namespace nift::rt {

std::atomic<std::uint64_t>& global_task_identity_counter() {
    static std::atomic<std::uint64_t> counter{1};
    return counter;
}

std::shared_ptr<TaskState> make_task_state() {
    return std::make_shared<TaskState>(global_task_identity_counter().fetch_add(1, std::memory_order_relaxed));
}

std::shared_ptr<TaskState> make_task_state_with_identity(std::uint64_t id) {
    return std::make_shared<TaskState>(id);
}

std::shared_ptr<TaskState> ensure_parallel_task_state(const std::shared_ptr<ParallelTaskRecord>& record) {
    if (!record) return {};
    std::lock_guard<std::mutex> lock(record->mutex);
    if (!record->task_state) {
        const std::uint64_t id = record->shared_id != 0
                                     ? record->shared_id
                                     : global_task_identity_counter().fetch_add(1, std::memory_order_relaxed);
        record->shared_id = id;  // identity and wire/same identity always agree
        record->task_state = make_task_state_with_identity(id);
        record->task_state->parallel = record;
    }
    return record->task_state;
}

bool task_state_cancelled(const std::shared_ptr<TaskState>& state) {
    if (!state) return false;
    if (const auto record = state->parallel.lock()) {
        std::lock_guard<std::mutex> lock(record->mutex);
        return record->cancelled;
    }
    std::lock_guard<std::mutex> lock(state->mutex);
    return state->cancelled;
}

bool task_state_take_cancelled(const std::shared_ptr<TaskState>& state) {
    if (!state) return false;
    if (const auto record = state->parallel.lock()) {
        std::lock_guard<std::mutex> lock(record->mutex);
        const bool cancelled = record->cancelled;
        record->cancelled = false;
        return cancelled;
    }
    std::lock_guard<std::mutex> lock(state->mutex);
    const bool cancelled = state->cancelled;
    state->cancelled = false;
    return cancelled;
}

bool task_state_request_cancel(const std::shared_ptr<TaskState>& state) {
    if (!state) return false;
    if (const auto record = state->parallel.lock()) {
        std::lock_guard<std::mutex> lock(record->mutex);
        if (record->state == ParallelTaskState::Pending && !record->completion_started && !record->cancelled) {
            record->cancelled = true;
            return true;
        }
        return false;
    }
    std::lock_guard<std::mutex> lock(state->mutex);
    if (state->terminal || state->cancelled) return false;
    state->cancelled = true;
    return true;
}

void task_state_mark_terminal(const std::shared_ptr<TaskState>& state) {
    if (!state) return;
    std::lock_guard<std::mutex> lock(state->mutex);
    state->terminal = true;
    state->wake = nullptr;
}

void task_state_set_wake(const std::shared_ptr<TaskState>& state, std::function<void()> wake) {
    if (!state) return;
    std::lock_guard<std::mutex> lock(state->mutex);
    state->wake = std::move(wake);
}

void task_state_clear_wake(const std::shared_ptr<TaskState>& state) {
    if (!state) return;
    std::lock_guard<std::mutex> lock(state->mutex);
    state->wake = nullptr;
}

void task_state_wake(const std::shared_ptr<TaskState>& state) {
    if (!state) return;
    std::function<void()> wake;
    {
        std::lock_guard<std::mutex> lock(state->mutex);
        if (!state->parallel.expired() || state->terminal) return;
        wake = state->wake;
    }
    if (wake) wake();
}

}  // namespace nift::rt
