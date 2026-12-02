#pragma once
// Internal representation and helpers of the CP23 shared concurrency registry
// (rt/shared_state.h): entry storage, the one registry mutex/CV, wire-value
// encode/decode and cancellation helpers shared by the split implementations.
#include "rt/isolate_transfer.h"
#include "rt/shared_state.h"
#include "rt/shared_gc.h"
#include "rt/parallel_task.h"
#include "rt/task_state.h"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>

namespace nift::rt::shared_detail {

enum class EntryKind : std::uint8_t { Mutex, AtomicInt, AtomicBool, Channel };

struct ChannelItem { TransferGraph value; bool consumed = false; };

struct Entry {
    explicit Entry(EntryKind kind) : kind(kind) {}
    ~Entry();
    SharedGcNode gc;
    std::uint64_t id = 0;
    EntryKind kind;
    bool locked = false;
    std::uint64_t owner = 0;
    TransferGraph value;
    std::atomic<std::int64_t> integer{0};
    std::atomic<bool> boolean{false};
    std::size_t capacity = 0;
    std::deque<std::shared_ptr<ChannelItem>> buffer;
    bool closed = false;
    // R11: cooperative tasks suspended in lock(), resumable by unlock().
    std::vector<std::weak_ptr<TaskState>> local_waiters;
};

struct Registry {
    std::recursive_mutex mutex;
    std::condition_variable_any cv;
    std::unordered_map<std::uint64_t, std::weak_ptr<Entry>> entries;
    std::unordered_map<std::uint64_t, std::weak_ptr<ParallelTaskRecord>> tasks;
    std::uint64_t next_id = 1;
};

// Null when `ready`, else why the wait fails (limit.exceeded): the blocking capacity, or (C141, D-085) `runtime`'s
// fatal limit, its first recorded reason: once a run has a fatal limit, no shared wait blocks (it would never end).
template<class Mutex, class Condition, class Predicate>
const char* wait_shared(std::unique_lock<Mutex>& lock, Condition& cv, const ParallelRuntime* runtime, Predicate ready) {
    const auto fatal = [runtime] { return kFatalWaits && runtime ? runtime->fatal_limit() : nullptr; };
    while (!ready()) {
        if (const char* why = fatal()) return why;
        lock.unlock();
        {
            ParallelBlock blocked;
            lock.lock();
            if (!blocked.admitted()) return ready() ? nullptr : "parallel blocking wait limit exceeded";
            cv.wait(lock, [&] { return ready() || fatal(); });
            lock.unlock();
        }
        lock.lock();  // predicate can change while reacquiring the CPU permit
    }
    return nullptr;
}

Registry& registry();
// Cancellation is stored under the task mutex. Pair its notification with the
// shared wait mutex so a waiter cannot test false and miss the only wake.
inline void notify_shared_cancellation() {
    Registry& r = registry();
    std::lock_guard<std::recursive_mutex> lock(r.mutex);
    r.cv.notify_all();
}

inline void fail(SharedOpError& error, const char* code, std::string message) {
    error.code = code;
    error.message = std::move(message);
}

std::shared_ptr<Entry> find_entry(const Value& handle, HandleKind kind);
std::shared_ptr<Entry> find_channel(const Value& handle);
Value add_entry(std::shared_ptr<Entry> entry, HandleKind kind);
bool cancelled(const std::shared_ptr<ParallelTaskRecord>& task);
inline bool cancelled(const std::shared_ptr<ParallelTaskRecord>& task, const std::shared_ptr<TaskState>& state) {
    return state ? task_state_cancelled(state) : cancelled(task);
}
inline bool take_cancelled(const std::shared_ptr<ParallelTaskRecord>& task, const std::shared_ptr<TaskState>& state) {
    return state ? task_state_take_cancelled(state) : take_task_cancelled(task);
}
bool encode_value(const Value& value, const TransferProtoMap* protos, TransferGraph& graph, SharedOpError& error);
bool decode_value(const TransferGraph& graph, const TransferProtoMap* protos, Value& value, SharedOpError& error);
bool int_operand(const Value& value, const char* what, std::int64_t& out, SharedOpError& error);

}  // namespace nift::rt::shared_detail
