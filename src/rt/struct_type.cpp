#include "rt/struct_type.h"

#include "rt/atom.h"

#include <atomic>
#include <mutex>
#include <unordered_map>

// rt-lint: cold-file struct descriptors are created at compile time and interned on transfer decode
namespace nift::rt {

namespace {
std::atomic<std::uint64_t> next_version{1};

// Deliberately immortal: descriptors can be released during static or thread
// teardown, and the table-removing counter deleter below must still reach the
// table then. The allocation is once per process, not once per schema version.
std::mutex& live_mutex() {
    static std::mutex* mutex = new std::mutex();
    return *mutex;
}
using LiveCounterTable = std::unordered_map<std::uint64_t, std::weak_ptr<StructLive>>;
LiveCounterTable& live_counters() {
    static LiveCounterTable* table = new LiveCounterTable();
    return *table;
}

// Remove a version's table entry once no descriptor for that version owns its
// counter. Erasing deallocates only (never allocates), so it is safe inside
// value destruction.
void erase_dead_counter(std::uint64_t version) {
    std::lock_guard<std::mutex> lock(live_mutex());
    LiveCounterTable& counters = live_counters();
    auto it = counters.find(version);
    if (it != counters.end() && it->second.expired()) counters.erase(it);
}
}

std::shared_ptr<StructLive> live_counter_for(std::uint64_t version) {
    {
        std::lock_guard<std::mutex> lock(live_mutex());
        LiveCounterTable& counters = live_counters();
        auto found = counters.find(version);
        if (found != counters.end()) {
            if (auto live = found->second.lock()) return live;
            counters.erase(found);
        }
        // Drop entries from descriptors that are gone so a long-running
        // process that creates many short-lived schema versions does not
        // accumulate one host allocation per version forever.
        for (auto it = counters.begin(); it != counters.end();) {
            if (it->second.expired()) it = counters.erase(it);
            else ++it;
        }
    }
    // Build the counter outside the mutex: a shared_ptr control-block
    // allocation failure invokes the deleter, which must not re-enter the
    // held mutex.
    auto candidate = std::shared_ptr<StructLive>(new StructLive(), [version](StructLive* dead) {
        delete dead;
        erase_dead_counter(version);
    });
    // Publish under the mutex. `candidate` is declared before the lock, so it
    // is destroyed after the lock is released on every exit path (including a
    // throwing insertion); the deleter therefore never runs while the mutex is
    // held.
    std::lock_guard<std::mutex> lock(live_mutex());
    LiveCounterTable& counters = live_counters();
    auto found = counters.find(version);
    if (found != counters.end()) {
        if (auto live = found->second.lock()) return live;  // lost the publish race
        counters.erase(found);
    }
    counters.emplace(version, candidate);
    return candidate;
}

std::ptrdiff_t StructType::position(std::string_view field) const noexcept {
    for (std::size_t i = 0; i < fields.size(); ++i)
        if (fields[i] == field) return static_cast<std::ptrdiff_t>(i);
    return -1;
}

bool StructType::same_content(const StructType& other) const noexcept {
    return version == other.version && name == other.name && fields == other.fields &&
           private_fields == other.private_fields;
}

std::shared_ptr<const StructType> StructType::make(std::string name, std::vector<std::string> fields,
                                                   std::vector<bool> private_fields) {
    auto type = std::make_shared<StructType>();
    type->name = std::move(name);
    private_fields.resize(fields.size(), true);  // review L1: a missing mask entry is private (fail closed)
    type->fields = std::move(fields);
    type->private_fields = std::move(private_fields);
    type->version = next_version.fetch_add(1, std::memory_order_relaxed);
    type->live = live_counter_for(type->version);
    return type;
}

std::shared_ptr<const StructType> StructTypeTable::intern(const StructType& content) {
    auto type = std::make_shared<StructType>(content);
    type->private_fields.resize(type->fields.size(), true);  // review L1: fail closed
    for (const auto& entry : entries_)
        if (entry->same_content(*type)) return entry;
    entries_.push_back(type);
    return entries_.back();
}

StructTypeTable& StructTypeTable::current() { return AtomTable::current().struct_types(); }

} // namespace nift::rt
