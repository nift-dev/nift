#pragma once
// CP24 invocation-owned composition graph. Cached units contain code only.
#include "Parser.h"
#include "PageObserver.h"
#include "rt/template_cache.h"
#include "rt/host/environment.h"
#include "rt/host/host_call.h"
#include "rt/host/host_trace.h"
#include "rt/host/path.h"
#include "rt/vm.h"

#include <deque>

namespace nift::detail::template_vm {

struct Statistics {
    std::size_t compiles = 0, hits = 0, executions = 0;
    double compile_us = 0, lookup_us = 0, setup_us = 0, execute_us = 0;
};
struct Failure {
    std::filesystem::path path;
    std::string source, message;
    std::uint32_t offset = 0;
    std::optional<rt::VmResult> vm;
    bool admission = true;
};
struct Node {
    std::shared_ptr<const rt::TemplateUnit> code;
    std::vector<std::string> values;
    std::vector<std::size_t> children;
    // Slot runtime state: 0 metadata/none, 1 child node, 2 deferred error,
    // 3 optional missing @content (empty output, still counts as content),
    // 4 lazy @path slot, 5 lazy conditional/loop @input slot,
    // 6 lazy conditional/loop @content slot.
    std::vector<std::uint8_t> slot_state;
    std::vector<std::string> slot_error;
    std::vector<std::string> slot_dependency;
    std::vector<std::uint8_t> lazy_path;
    std::vector<std::vector<std::filesystem::path>> slot_absent;
    std::string dependency, output;
};

// Destruction/lifetime contract: VM objects are local to execute_node(), and
// die before their borrowed values/HostCallEnv/PathPolicy/PageObserver. No
// cached unit owns any invocation pointer. No async, handles or callbacks are
// admitted.
class Invocation {
public:
    Invocation(RenderHost& host, TrackedInfo& tracked, RenderResult& result,
               const RenderSource* page, bool observing, rt::TemplateCache& cache, Statistics& statistics);
    // Services contain pointers to our observer/path members: this scope has
    // one stable address until all borrowing VMs and unwind state are gone.
    Invocation(const Invocation&) = delete;
    Invocation& operator=(const Invocation&) = delete;
    Invocation(Invocation&&) = delete;
    Invocation& operator=(Invocation&&) = delete;
    bool prepare(std::string_view source, const std::filesystem::path& path,
                 bool require_content, bool source_is_page);
    bool execute();
    Failure failure;
    Statistics& statistics;
private:
    static constexpr std::size_t none = static_cast<std::size_t>(-1);
    RenderHost& host_;
    TrackedInfo& tracked_;
    RenderResult& result_;
    const RenderSource* page_;
    rt::TemplateCache& cache_;
    PageObserver observer_;
    rt::host::PathPolicy paths_;
    rt::host::HostCallEnv services_;
    rt::host::Environment environment_;
    std::deque<Node> nodes_;
    std::vector<std::size_t> active_;
    std::vector<std::size_t> execution_stack_;
    std::size_t lazy_input_slots_ = 0;
    std::size_t lazy_content_slots_ = 0;
    std::size_t static_contents_ = 0;
    std::size_t executed_contents_ = 0;
    bool require_content_ = false;
    std::size_t current_node_ = none;
    bool slot_failed_ = false;
    std::vector<rt::Value> template_globals_;
    bool reject(const std::filesystem::path& path, std::string_view source, std::uint32_t offset,
                std::string message, bool admission = true);
    std::size_t add(std::string_view source, const std::filesystem::path& path,
                    std::string dependency, bool page_body,
                    const std::vector<std::string>& inherited_variables = {});
    bool prepare_slot(std::size_t parent, std::size_t slot_index);
    bool prepare_nodes(std::size_t root);
    bool resolve_input_slot(std::size_t parent, std::size_t slot_index, bool runtime);
    bool resolve_content_slot(std::size_t parent, std::size_t slot_index);
    void sync_template_globals();
    bool execute_node(std::size_t index);
    bool insert_slot(std::uint16_t slot_index, std::string& text);
    static const char* insert_thunk(void* context, std::uint16_t slot, std::string* text);
    static const char* resolve_path_thunk(void* context, std::uint16_t slot, std::string* text);
    bool resolve_path(const std::string& argument, std::string& out, std::string& error);
    std::string metadata(const std::string& key) const;
    bool binding(const std::string& key, std::string& value);
};

void present_failure(RenderResult& result, const TrackedInfo& tracked, const Failure& failure);
void report(const Statistics& statistics, const std::string& page, bool ok, const std::string& message,
            bool fallback = false);

} // namespace nift::detail::template_vm
