#include "ParserVmTemplateGraph.h"
#include "HostTrace.h"

#include <algorithm>
#include <chrono>
#include <utility>

namespace nift::detail::template_vm {
namespace fs = std::filesystem;
namespace {
using Clock = std::chrono::steady_clock;
double elapsed(Clock::time_point start) {
    return std::chrono::duration<double, std::micro>(Clock::now() - start).count();
}
}

Invocation::Invocation(RenderHost& host, TrackedInfo& tracked, RenderResult& result,
                       const RenderSource* page, bool observing, rt::TemplateCache& cache, Statistics& stats)
    : statistics(stats), host_(host), tracked_(tracked), result_(result), page_(page), cache_(cache),
      observer_(host, result, {observing, false}) {
    paths_.standalone = false;
    paths_.base = host.root();
    environment_.context = &host_;
    environment_.lookup = [](const void* context, const std::string& name) {
        return static_cast<const RenderHost*>(context)->environment(name);
    };
    services_.paths = &paths_;
    services_.observer = &observer_;
    services_.trace = trace::enabled() ? &rt::host::TraceChannel::process_default() : nullptr;
}

bool Invocation::reject(const fs::path& path, std::string_view source, std::uint32_t offset,
                        std::string message) {
    failure = {path, std::string(source), std::move(message), offset, std::nullopt};
    return false;
}

std::string Invocation::metadata(const std::string& key) const {
    if (key == "title" || key == "page.title") return tracked_.title;
    if (key == "name" || key == "page.name") return tracked_.name;
    if (key == "content-path" || key == "page.path") return host_.relative(host_.content_path(tracked_));
    if (key == "output-path" || key == "page.output_path") return host_.relative(host_.output_path(tracked_));
    return tracked_.template_path;
}

bool Invocation::binding(const std::string& key, std::string& value) {
    const auto* supplied = host_.binding(key);
    if (supplied && *supplied) {
        const auto& input = **supplied;
        if (!input.is_string() && !input.is_number() && !input.is_bool() && !input.is_null()) return false;
        value = input.is_string() ? input.string : input.dump(0);
    } else value = metadata(key);
    return true;
}

std::size_t Invocation::add(std::string_view source, const fs::path& path,
                            std::string dependency, bool page_body) {
    if (nodes_.size() >= 4096) {
        reject(path, source, 0, "NIFT_VM_TEMPLATES refused: template-graph-limit");
        return none;
    }
    for (auto index : active_) {
        if (nodes_[index].code->path != path.generic_string()) continue;
        reject(path, source, 0, "NIFT_VM_TEMPLATES refused: template-input-cycle");
        return none;
    }
    if ((page_body && (source.substr(0, 4) == "---\n" || source.substr(0, 5) == "---\r\n"))) {
        reject(path, source, 0, "NIFT_VM_TEMPLATES refused: template-frontmatter-unadmitted");
        return none;
    }
    const auto start = Clock::now();
    auto found = cache_.lookup(path.generic_string(), std::string(source), true);
    if (found.reused) { ++statistics.hits; statistics.lookup_us += elapsed(start); }
    else { ++statistics.compiles; statistics.compile_us += elapsed(start); }
    if (!found.unit) {
        reject(path, source, found.offset, "NIFT_VM_TEMPLATES refused: " + found.reason);
        return none;
    }
    Node node;
    node.code = std::move(found.unit);
    node.dependency = std::move(dependency);
    node.values.resize(node.code->slots.size());
    node.children.resize(node.code->slots.size(), none);
    for (std::size_t k = 0; k < node.code->slots.size(); ++k) {
        const auto& slot = node.code->slots[k];
        if (slot.kind != rt::TemplateSlotKind::Metadata) continue;
        if (!binding(slot.name, node.values[k])) {
            reject(path, source, slot.offset, "NIFT_VM_TEMPLATES refused: template-binding-value-unadmitted");
            return none;
        }
        if (node.values[k].find('\x1f') == std::string::npos) continue;
        reject(path, source, slot.offset, "NIFT_VM_TEMPLATES refused: template-binding-control-byte");
        return none;
    }
    nodes_.push_back(std::move(node));
    return nodes_.size() - 1;
}

std::size_t Invocation::child(std::size_t parent, const rt::TemplateSlot& slot) {
    const auto code = nodes_[parent].code;
    fs::path path;
    std::string dependency;
    const bool content = slot.kind == rt::TemplateSlotKind::Content;
    const auto fail = [&](std::string message) {
        reject(code->path, code->source, slot.offset, std::move(message)); return none;
    };
    if (content) {
        if (!page_) return fail("@content requires a page source; render with a page and template, or use @input for a partial");
        if (++contents_ > 1) return fail("@content may be executed exactly once for a templated tracked item");
        if (page_->path.empty()) return fail("NIFT_VM_TEMPLATES refused: template-memory-page");
        path = fs::absolute(page_->path).lexically_normal();
        dependency = page_->dependency.empty() ? host_.relative(path) : page_->dependency;
    } else {
        // Resolve only pre-admitted scalar metadata, once, without evaluating
        // script or recursively interpolating the resulting value.
        std::string selected;
        for (std::size_t k = 0; k < slot.name.size();) {
            if (slot.name.compare(k, 2, "$[") != 0) { selected += slot.name[k++]; continue; }
            const auto end = slot.name.find(']', k + 2);
            if (end == std::string::npos) return fail("NIFT_VM_TEMPLATES internal failure: invalid input slot");
            std::string value;
            if (!binding(slot.name.substr(k + 2, end - k - 2), value))
                return fail("NIFT_VM_TEMPLATES refused: template-binding-value-unadmitted");
            if (value.find_first_of(std::string("\0\x1f", 2)) != std::string::npos)
                return fail("NIFT_VM_TEMPLATES refused: template-binding-control-byte");
            selected += value;
            k = end + 1;
        }
        path = selected;
        if (path.is_relative()) {
            const auto directory = fs::path(code->path).parent_path();
            const auto relative = directory / path;
            const bool shadowed = !directory.empty() && host_.source_exists(relative);
            if (!shadowed && !directory.empty()) absent_.push_back(relative);
            path = shadowed ? relative : host_.root() / path;
        }
        if (!host_.source_exists(path)) return fail("@input path does not exist: " + selected);
        path = fs::absolute(path).lexically_normal();
        dependency = host_.relative(path);
    }
    const auto input = host_.read_shared_source(path);
    if (trace::enabled()) trace::emit("read-source", path.generic_string(),
        input.status == nift::HostStatus::Error ? "error" : input.content ? "ok" : "missing");
    if (input.status == nift::HostStatus::Error) return fail(input.error);
    if (!input.content) return fail(content ? "content file is not readable" : "input file is not readable");
    return add(*input.content, path, std::move(dependency), content);
}

bool Invocation::prepare(std::string_view source, const fs::path& path,
                         bool require_content, bool source_is_page) {
    if (add(source, path, {}, source_is_page) == none) return false;
    struct Cursor { std::size_t node, slot; };
    std::vector<Cursor> stack{{0, 0}};
    active_.push_back(0);
    while (!stack.empty()) {
        if (stack.size() > 65) return reject(path, source, 0, "maximum template parse depth exceeded (possible recursion)");
        auto& cursor = stack.back();
        const auto unit = nodes_[cursor.node].code;
        if (cursor.slot == unit->slots.size()) {
            order_.push_back(cursor.node);
            stack.pop_back(); active_.pop_back();
            continue;
        }
        const auto parent = cursor.node, index = cursor.slot++;
        const auto slot = unit->slots[index];
        if (slot.kind == rt::TemplateSlotKind::Metadata) continue;
        const auto next = child(parent, slot);
        if (next == none) return false;
        nodes_[parent].children[index] = next;
        stack.push_back({next, 0}); active_.push_back(next);
    }
    if (require_content && contents_ != 1)
        return reject(path, source, 0, "templated tracked items must execute exactly one @content; add @content through the template/input graph or omit the tracked template field");
    return true;
}

bool Invocation::execute() {
    // Admission is complete before page attribution or any VM/Host expression.
    for (const auto& path : absent_) observer_.presence(path, false, {});
    for (const auto& node : nodes_)
        if (!node.dependency.empty()) result_.dependencies.insert(node.dependency);
    for (auto index : order_) {
        auto& node = nodes_[index];
        for (std::size_t k = 0; k < node.children.size(); ++k)
            if (node.children[k] != none) node.values[k] = std::move(nodes_[node.children[k]].output);
        rt::VmOptions options;
        options.host_env = &services_;
        options.environment = &environment_;
        options.source_map = &node.code->source_map;
        options.template_values = &node.values;
        options.template_output = &output_state_;
        output_state_.blocks.clear();
        output_state_.loops.clear();
        rt::VmResult run;
        {
            const auto setup = Clock::now();
            rt::Vm vm(*node.code->program, options);
            statistics.setup_us += elapsed(setup);
            const auto start = Clock::now();
            ++statistics.executions;
            run = vm.run(node.output);
            statistics.execute_us += elapsed(start);
        } // VM and its unwind/stack values die while borrowed services live.
        if (run.reason == rt::StopReason::None) continue;
        reject(node.code->path, node.code->source, node.code->display_offset(run.offset),
               run.reason == rt::StopReason::Internal ? "NIFT_VM_TEMPLATES internal failure: " + run.message : run.message);
        failure.vm = std::move(run);
        return false;
    }
    result_.content_count = contents_;
    result_.content_used = contents_ != 0;
    result_.output = std::move(nodes_.front().output);
    return true;
}

} // namespace nift::detail::template_vm
