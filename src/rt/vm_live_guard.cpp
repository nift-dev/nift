#include "rt/vm_live_guard.h"
// rt-lint: cold-file R4 live-injection callable containment barrier

#include "rt/future.h"
#include "rt/heap.h"

#include <algorithm>
#include <unordered_set>
#include <utility>
#include <vector>

namespace nift::rt {

namespace {
void push_children(const Value& value, std::vector<Value>& pending) {
    switch (value.kind()) {
        case Kind::Function:
            for (const Value& upvalue : value.heap_as<FunctionObject>()->upvalues) pending.push_back(upvalue);
            return;
        case Kind::Array:
            for (const Value& item : value.heap_as<ArrayObject>()->items) pending.push_back(item);
            return;
        case Kind::Object:
            for (const auto& entry : value.heap_as<ObjectObject>()->entries) pending.push_back(entry.second);
            return;
        case Kind::Struct:
            for (const auto& field : value.heap_as<StructObject>()->fields) pending.push_back(field.second);
            return;
        case Kind::Collection:
            for (const Value& item : value.heap_as<CollectionObject>()->items) pending.push_back(item);
            return;
        case Kind::Cell:
            pending.push_back(value.heap_as<CellObject>()->value);
            return;
        case Kind::Error: {
            const auto* error = value.heap_as<ErrorObject>();
            if (error) pending.push_back(error->cause);
            return;
        }
        case Kind::Future: {
            const auto* future = value.heap_as<FutureObject>();
            if (!future) return;
            pending.push_back(future->result);
            pending.push_back(future->error);
            return;
        }
        default: return;
    }
}
} // namespace

bool contains_unsafe_callable(const Value& value, const std::vector<const void*>* child_codes, int depth) {
    (void)depth;
    if (child_codes == nullptr || child_codes->empty()) return false;
    std::unordered_set<const void*> seen;
    std::vector<Value> pending{value};
    while (!pending.empty()) {
        const Value current = std::move(pending.back());
        pending.pop_back();
        if (current.is(Kind::Function)) {
            const auto* function = current.heap_as<FunctionObject>();
            if (std::find(child_codes->begin(), child_codes->end(), function->code) != child_codes->end())
                return true;
        }
        if (!current.is_heap()) continue;
        if (!seen.insert(current.heap()).second) continue;
        push_children(current, pending);
    }
    return false;
}

bool reject_unsafe_callable(const Value& value, const std::vector<const void*>* child_codes, Fault& fault) {
    if (!contains_unsafe_callable(value, child_codes)) return false;
    raise(fault, StopReason::Error, "injected callable cannot escape the live injection");
    return true;
}

bool reject_unsafe_callable_store(const Value& receiver, const Value& stored,
                                  const std::vector<const void*>* child_codes,
                                  std::vector<const void*>* caller_owned, Fault& fault) {
    if (caller_owned == nullptr || !receiver.is_heap()) return false;
    if (!std::binary_search(caller_owned->begin(), caller_owned->end(), static_cast<const void*>(receiver.heap())))
        return false;
    if (reject_unsafe_callable(stored, child_codes, fault)) return true;
    adopt_live_owned_containers(stored, caller_owned);
    return false;
}

void adopt_live_owned_containers(const Value& value, std::vector<const void*>* caller_owned) {
    if (caller_owned == nullptr) return;
    std::vector<const void*> added;
    collect_live_owned_containers(value, added);
    for (const void* object : added) {
        const auto at = std::lower_bound(caller_owned->begin(), caller_owned->end(), object);
        if (at == caller_owned->end() || *at != object) caller_owned->insert(at, object);
    }
}

bool retain_escaped_callables(const Value& value, const std::vector<const void*>* child_codes,
                              const std::shared_ptr<const Program>& owner) {
    if (child_codes == nullptr || child_codes->empty()) return false;
    bool found = false;
    std::unordered_set<const void*> seen;
    std::vector<Value> pending{value};
    while (!pending.empty()) {
        const Value current = std::move(pending.back());
        pending.pop_back();
        if (current.is(Kind::Function)) {
            auto* function = current.heap_as<FunctionObject>();
            if (std::find(child_codes->begin(), child_codes->end(), function->code) != child_codes->end()) {
                found = true;
                if (!function->program_owner) function->program_owner = owner;
            }
        }
        if (!current.is_heap()) continue;
        if (!seen.insert(current.heap()).second) continue;
        push_children(current, pending);
    }
    return found;
}

void collect_live_owned_containers(const Value& value, std::vector<const void*>& out) {
    std::unordered_set<const void*> seen;
    std::vector<Value> pending{value};
    while (!pending.empty()) {
        const Value current = std::move(pending.back());
        pending.pop_back();
        if (!current.is_heap()) continue;
        const void* object = current.heap();
        if (!seen.insert(object).second) continue;
        out.push_back(object);
        push_children(current, pending);
    }
}

} // namespace nift::rt
