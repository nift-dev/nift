#include "rt/parallel_pins.h"
#include "rt/parallel_task.h"

namespace nift::rt {

void ParallelRuntime::pin_versions(const std::vector<std::uint64_t>& versions) {
    std::lock_guard<std::mutex> lock(mutex_);
    for (std::uint64_t version : versions) ++pinned_versions_[version];
}
void ParallelRuntime::unpin_versions(const std::vector<std::uint64_t>& versions) {
    std::lock_guard<std::mutex> lock(mutex_);
    for (std::uint64_t version : versions) {
        auto found = pinned_versions_.find(version);
        if (found == pinned_versions_.end()) continue;
        if (--found->second == 0) pinned_versions_.erase(found);
    }
}
bool ParallelRuntime::version_pinned(std::uint64_t version) const {
    std::lock_guard<std::mutex> lock(mutex_);
    return pinned_versions_.find(version) != pinned_versions_.end();
}
}
