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
};
struct Node {
    std::shared_ptr<const rt::TemplateUnit> code;
    std::vector<std::string> values;
    std::vector<std::size_t> children;
    std::string dependency, output;
};

// Destruction/lifetime contract: VM objects are local to execute(), and die
// before their borrowed values/HostCallEnv/PathPolicy/PageObserver. No cached
// unit owns any invocation pointer. No async, handles or callbacks are admitted.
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
    std::vector<Node> nodes_;
    std::vector<std::size_t> order_, active_;
    std::vector<std::filesystem::path> absent_;
    rt::TemplateOutputState output_state_;
    std::size_t contents_ = 0;
    bool reject(const std::filesystem::path& path, std::string_view source, std::uint32_t offset,
                std::string message);
    std::size_t add(std::string_view source, const std::filesystem::path& path,
                    std::string dependency, bool page_body);
    std::size_t child(std::size_t parent, const rt::TemplateSlot& slot);
    std::string metadata(const std::string& key) const;
    bool binding(const std::string& key, std::string& value);
};

void present_failure(RenderResult& result, const TrackedInfo& tracked, const Failure& failure);
void report(const Statistics& statistics, const std::string& page, bool ok, const std::string& message);

} // namespace nift::detail::template_vm
