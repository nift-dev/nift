#include "rt/struct_type.h"

#include "rt/atom.h"

#include <atomic>
#include <mutex>
#include <unordered_map>

// rt-lint: cold-file struct descriptors are created at compile time and interned on transfer decode
namespace nift::rt {

namespace {
std::atomic<std::uint64_t> next_version{1};
std::mutex live_mutex;
std::unordered_map<std::uint64_t, std::weak_ptr<StructLive>> live_counters;
}

std::shared_ptr<StructLive> live_counter_for(std::uint64_t version) {
    std::lock_guard<std::mutex> lock(live_mutex);
    auto found = live_counters.find(version);
    if (found != live_counters.end()) {
        if (auto live = found->second.lock()) return live;
    }
    auto live = std::make_shared<StructLive>();
    live_counters[version] = live;
    return live;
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
