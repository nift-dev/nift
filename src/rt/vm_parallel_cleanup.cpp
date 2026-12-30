#include "rt/vm_parallel_cleanup.h"
#include "rt/vm_coro.h"
#include "rt/parallel_task.h"
#include "rt/shared_state_internal.h"

#include <cstdlib>

// rt-lint: cold-file emergency structured task cleanup
namespace nift::rt {
// CP23 x CP19 (reconciliation item 1): workers settle (abort, then join)
// before the HandleTable shuts down, so no worker can use a resource that is
// being closed; the table shutdown is CP19's (it may be a persistent session's).
Vm::~Vm() {
    release_sort_protection();  // B2 (owner E): no protected receiver outlives its VM
    coro_abort_parallel();
    if (!options_.template_output) handle_table_.shutdown_noexcept();
}
// CP23 x CP19 (item 2): tasks finish and their output drains first; the Script
// context then closes through CP19's complete_run, which keeps a persistent
// session's context open across commands (finish_session_resources closes it).
void Vm::finish_run(VmResult& result, std::string& output) {
    coro_output_ = nullptr;
    if (session_globals_) options_.session_globals = session_globals_;  // a task may have been running
    if (coro_ && (!session_globals_ || coro_->draining)) coro_teardown(result);
    drain_parallel_output(output);
    complete_run(result);
}
void Vm::coro_abort_parallel() noexcept {
    if (!coro_ || coro_->parallel_live.empty()) return;
    for (const auto& record : coro_->parallel_live) {
        if (!record || record->complete()) continue;
        if (coro_->parallel && coro_->parallel->cancel_queued(record)) continue;
        {
            std::lock_guard<std::mutex> lock(record->mutex);
            if (record->state == ParallelTaskState::Pending) record->cancelled = true;
        }
        notify_parallel_wait_states(record);
    }
    shared_detail::notify_shared_cancellation();
    for (const auto& record : coro_->parallel_live) {
        if (!record || record->complete()) continue;
#if defined(NIFT_ASYNC_MEMORY_MUTANT) && (NIFT_ASYNC_MEMORY_MUTANT == 9 || NIFT_ASYNC_MEMORY_MUTANT >= 11)
        // C141a (M17), test-only: with NIFT_TEST_CLEANUP_AFTER_RESUMER set, this cleanup wait first waits until a
        // worker is waiting to resume: the one schedule in which the starving block's notify matters.
        if (coro_->parallel && std::getenv("NIFT_TEST_CLEANUP_AFTER_RESUMER"))
            wait_for_test([this] { return coro_->parallel->resuming_for_test(); });
#endif
        ParallelBlock blocked(ParallelWaitKind::Cleanup, record->spawn_offset);  // C141: never throws here
        std::unique_lock<std::mutex> lock(record->mutex);
        record->cv.wait(lock, [&] { return record->state != ParallelTaskState::Pending; });
    }
}
}
