#include "ParserVmTemplateGraph.h"
#include "rt/template_output.h"
#include "HostTrace.h"
#include "FrontMatter.h"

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
                        std::string message, bool admission) {
    failure = {path, std::string(source), std::move(message), offset, std::nullopt, admission};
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

bool Invocation::resolve_path(const std::string& argument, std::string& out, std::string& error) {
    if (!host_.has_output_context()) {
        error = "@path requires a path context; set the current output on the render context to resolve '" + argument + "'";
        return false;
    }
    const fs::path output = host_.output_path(tracked_);
    const bool absolute_404 = (tracked_.name == "404");
    const fs::path base = output.parent_path();
    fs::path destination;
    bool index_page = false;
    const auto target = host_.tracked_output_path(argument);
    if (target) {
        destination = target->path;
        index_page = target->index_page;
    } else {
        destination = (host_.root() / argument).lexically_normal();
        if (!host_.source_exists(destination)) {
            error = "'" + argument + "' is neither a tracked name nor a file that exists";
            return false;
        }
    }
    // Requirement observations belong to the executed @path occurrence, not
    // to parsing an unselected conditional branch.
    if (target) result_.reqs.insert(host_.relative(target->path.lexically_normal()));
    else result_.reqs.insert(host_.relative((host_.root() / argument).lexically_normal()));
    if (absolute_404) {
        const fs::path web_root = (host_.root() / host_.output_dir()).lexically_normal();
        fs::path web_rel = destination.lexically_normal().lexically_relative(web_root.lexically_normal());
        const std::string web_rel_str = web_rel.generic_string();
        const bool escapes_web_root = web_rel_str == ".." || web_rel_str.rfind("../", 0) == 0;
        if (!escapes_web_root) {
            if (index_page) {
                const std::string dir = web_rel.parent_path().generic_string();
                if (dir.empty() || dir == ".") { out = "/"; return true; }
                std::string p = "/" + dir;
                if (p.back() != '/') p += '/';
                out = p;
                return true;
            }
            out = "/" + web_rel_str;
            return true;
        }
    }
    fs::path relative_path = destination.lexically_normal().lexically_relative(base.lexically_normal());
    std::string relative = relative_path.empty() ? destination.generic_string() : relative_path.generic_string();
    if (index_page && destination.filename().generic_string().rfind("index", 0) == 0) {
        relative_path = destination.parent_path().lexically_normal().lexically_relative(base.lexically_normal());
        relative = relative_path.empty() ? destination.parent_path().generic_string() : relative_path.generic_string();
        if (relative.empty() || relative == ".") { out = "./"; return true; }
        if (relative.back() != '/') relative += '/';
        out = relative;
        return true;
    }
    if (relative.find('/') == std::string::npos && relative.rfind("..", 0) != 0) relative = "./" + relative;
    out = relative;
    return true;
}

std::size_t Invocation::add(std::string_view source, const fs::path& path,
                            std::string dependency, bool page_body,
                            const std::vector<std::string>& inherited_variables) {
    if (nodes_.size() >= 4096) {
        reject(path, source, 0, "NIFT_VM_TEMPLATES refused: template-graph-limit");
        return none;
    }
    for (auto index : active_) {
        if (nodes_[index].code->path != path.generic_string()) continue;
        reject(path, source, 0, "NIFT_VM_TEMPLATES refused: template-input-cycle");
        return none;
    }
    for (auto index : execution_stack_) {
        if (nodes_[index].code->path != path.generic_string()) continue;
        reject(path, source, 0, "NIFT_VM_TEMPLATES refused: template-input-cycle");
        return none;
    }
    if ((page_body && (source.substr(0, 4) == "---\n" || source.substr(0, 5) == "---\r\n"))) {
        reject(path, source, 0, "NIFT_VM_TEMPLATES refused: template-frontmatter-unadmitted");
        return none;
    }
    const auto start = Clock::now();
    auto found = cache_.lookup(path.generic_string(), source, true, inherited_variables);
    if (found.reused) { ++statistics.hits; statistics.lookup_us += elapsed(start); }
    else { ++statistics.compiles; statistics.compile_us += elapsed(start); }
    if (!found.unit) {
        reject(path, source, found.offset, "NIFT_VM_TEMPLATES refused: " + found.reason);
        return none;
    }
    Node node;
    node.code = std::move(found.unit);
    node.dependency = std::move(dependency);
    const auto slots = node.code->slots.size();
    node.values.resize(slots);
    node.children.resize(slots, none);
    node.slot_state.assign(slots, 0);
    node.slot_error.resize(slots);
    node.slot_dependency.resize(slots);
    node.slot_absent.resize(slots);
    node.lazy_path.assign(slots, 0);
    for (std::size_t k = 0; k < slots; ++k) {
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

bool Invocation::prepare_slot(std::size_t parent, std::size_t slot_index) {
    const auto parent_code = nodes_[parent].code;
    const auto slot = parent_code->slots[slot_index];
    const auto defer_error = [&](std::string message, std::string dependency) {
        nodes_[parent].slot_state[slot_index] = 2;
        nodes_[parent].slot_error[slot_index] = std::move(message);
        nodes_[parent].slot_dependency[slot_index] = std::move(dependency);
        return true;
    };
    const auto defer_optional_content = [&]() {
        nodes_[parent].slot_state[slot_index] = 3;
        nodes_[parent].slot_dependency[slot_index].clear();
        return true;
    };
    const auto fail = [&](std::string message) {
        reject(parent_code->path, parent_code->source, slot.offset, std::move(message));
        return false;
    };
    fs::path path;
    std::string dependency;
    std::string source;
    bool have_source = false;
    if (slot.kind == rt::TemplateSlotKind::Path) {
        // Resolve at execution: a path in an unselected conditional/zero-trip
        // loop must neither fail nor record a requirement.
        nodes_[parent].lazy_path[slot_index] = 1;
        nodes_[parent].slot_state[slot_index] = 4;
        return true;
    }
    if (slot.kind == rt::TemplateSlotKind::Content && slot.deferred) {
        // Conditional/loop @content is resolved only if its insert call runs.
        nodes_[parent].slot_state[slot_index] = 6;
        ++lazy_content_slots_;
        return true;
    }
    if (slot.kind == rt::TemplateSlotKind::Input && slot.deferred) {
        // Conditional/loop @input is resolved only if its insert call executes.
        nodes_[parent].slot_state[slot_index] = 5;
        ++lazy_input_slots_;
        return true;
    }
    const bool content = slot.kind == rt::TemplateSlotKind::Content;
    if (content) {
        ++static_contents_;
        if (!page_) return defer_error(
            "@content requires a page source; render with a page and template, or use @input for a partial", {});
        if (page_->path.empty()) {
            path = fs::path(page_->logical_name);
            source = page_->text;
            have_source = true;
        } else {
            path = fs::absolute(page_->path).lexically_normal();
            dependency = page_->dependency.empty() ? host_.relative(path) : page_->dependency;
            const auto input = host_.read_shared_source(path);
            if (trace::enabled()) trace::emit("read-source", path.generic_string(),
                input.status == nift::HostStatus::Error ? "error" : input.content ? "ok" : "missing");
            if (input.status == nift::HostStatus::Error)
                return defer_error(input.error, {});
            if (!input.content) {
                if (host_.optional_content()) return defer_optional_content();
                return defer_error("content file is not readable", {});
            }
            const auto fm = frontmatter::parse_inline(*input.content);
            source = fm.body;
            have_source = true;
        }
    } else {
        return resolve_input_slot(parent, slot_index, false);
    }
    if (!have_source) return fail("NIFT_VM_TEMPLATES internal failure: missing child source");
    std::vector<std::string> inherited;
    if (slot_index < parent_code->slot_scopes.size())
        inherited = parent_code->slot_scopes[slot_index];
    const auto child = add(source, path, dependency, false, inherited);
    if (child == none) return false;
    nodes_[parent].slot_state[slot_index] = 1;
    nodes_[parent].slot_dependency[slot_index] = std::move(dependency);
    nodes_[parent].children[slot_index] = child;
    return true;
}

bool Invocation::resolve_input_slot(std::size_t parent, std::size_t slot_index, bool runtime) {
    const auto parent_code = nodes_[parent].code;
    const auto slot = parent_code->slots[slot_index];
    const auto fail = [&](std::string message) {
        slot_failed_ = runtime;
        reject(parent_code->path, parent_code->source, slot.offset, std::move(message), !runtime);
        return false;
    };
    const auto defer_error = [&](std::string message, std::string dependency) {
        nodes_[parent].slot_state[slot_index] = 2;
        nodes_[parent].slot_error[slot_index] = std::move(message);
        nodes_[parent].slot_dependency[slot_index] = std::move(dependency);
        return true;
    };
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
    fs::path path = selected;
    if (path.is_relative()) {
        const auto directory = fs::path(parent_code->path).parent_path();
        const auto relative = directory / path;
        const bool shadowed = !directory.empty() && host_.source_exists(relative);
        if (!shadowed && !directory.empty()) nodes_[parent].slot_absent[slot_index].push_back(relative);
        path = shadowed ? relative : host_.root() / path;
    }
    if (!host_.source_exists(path))
        return defer_error("@input path does not exist: " + selected, {});
    path = fs::absolute(path).lexically_normal();
    std::string dependency = host_.relative(path);
    const auto input = host_.read_shared_source(path);
    if (trace::enabled()) trace::emit("read-source", path.generic_string(),
        input.status == nift::HostStatus::Error ? "error" : input.content ? "ok" : "missing");
    if (input.status == nift::HostStatus::Error)
        return defer_error(input.error, dependency);
    if (!input.content) return defer_error("input file is not readable", dependency);
    const std::string& source = *input.content;
    std::vector<std::string> inherited;
    if (slot_index < parent_code->slot_scopes.size())
        inherited = parent_code->slot_scopes[slot_index];
    if (runtime && slot.kind == rt::TemplateSlotKind::Input) {
        for (auto index : execution_stack_) {
            if (nodes_[index].code->path != path.generic_string()) continue;
            slot_failed_ = true;
            reject(parent_code->path, parent_code->source, slot.offset,
                   "NIFT_VM_TEMPLATES refused: template-input-cycle", false);
            return false;
        }
    }
    const auto child = add(source, path, dependency, false, inherited);
    if (child == none) {
        if (runtime) { failure.admission = false; slot_failed_ = true; }
        return false;
    }
    if (runtime && !prepare_nodes(child)) {
        failure.admission = false;
        slot_failed_ = true;
        return false;
    }
    if (runtime) sync_template_globals();
    nodes_[parent].slot_state[slot_index] = 1;
    nodes_[parent].slot_dependency[slot_index] = std::move(dependency);
    nodes_[parent].children[slot_index] = child;
    return true;
}

void Invocation::sync_template_globals() {
    const std::size_t slots = cache_.variable_slot_count();
    if (template_globals_.size() < slots) template_globals_.resize(slots);
}

bool Invocation::resolve_content_slot(std::size_t parent, std::size_t slot_index) {
    const auto parent_code = nodes_[parent].code;
    const auto slot = parent_code->slots[slot_index];
    const auto defer_error = [&](std::string message, std::string dependency) {
        nodes_[parent].slot_state[slot_index] = 2;
        nodes_[parent].slot_error[slot_index] = std::move(message);
        nodes_[parent].slot_dependency[slot_index] = std::move(dependency);
        return true;
    };
    const auto defer_optional_content = [&]() {
        nodes_[parent].slot_state[slot_index] = 3;
        nodes_[parent].slot_dependency[slot_index].clear();
        return true;
    };
    const auto fail = [&](std::string message) {
        slot_failed_ = true;
        reject(parent_code->path, parent_code->source, slot.offset, std::move(message), false);
        return false;
    };
    ++static_contents_;
    if (!page_) return defer_error(
        "@content requires a page source; render with a page and template, or use @input for a partial", {});
    fs::path path;
    std::string dependency;
    std::string source;
    if (page_->path.empty()) {
        path = fs::path(page_->logical_name);
        source = page_->text;
    } else {
        path = fs::absolute(page_->path).lexically_normal();
        dependency = page_->dependency.empty() ? host_.relative(path) : page_->dependency;
        const auto input = host_.read_shared_source(path);
        if (trace::enabled()) trace::emit("read-source", path.generic_string(),
            input.status == nift::HostStatus::Error ? "error" : input.content ? "ok" : "missing");
        if (input.status == nift::HostStatus::Error)
            return defer_error(input.error, {});
        if (!input.content) {
            if (host_.optional_content()) return defer_optional_content();
            return defer_error("content file is not readable", {});
        }
        const auto fm = frontmatter::parse_inline(*input.content);
        source = fm.body;
    }
    std::vector<std::string> inherited;
    if (slot_index < parent_code->slot_scopes.size())
        inherited = parent_code->slot_scopes[slot_index];
    const auto child = add(source, path, dependency, false, inherited);
    if (child == none) {
        failure.admission = false;
        slot_failed_ = true;
        return false;
    }
    if (!prepare_nodes(child)) {
        failure.admission = false;
        slot_failed_ = true;
        return false;
    }
    sync_template_globals();
    nodes_[parent].slot_state[slot_index] = 1;
    nodes_[parent].slot_dependency[slot_index] = std::move(dependency);
    nodes_[parent].children[slot_index] = child;
    return true;
}

bool Invocation::prepare_nodes(std::size_t root) {
    struct Cursor { std::size_t node, slot; };
    std::vector<Cursor> stack{{root, 0}};
    active_.push_back(root);
    struct ActiveGuard {
        std::vector<std::size_t>& active;
        std::size_t count;
        ~ActiveGuard() { while (active.size() > count) active.pop_back(); }
    } guard{active_, active_.size()};
    while (!stack.empty()) {
        if (stack.size() > 65) return reject(nodes_[root].code->path, nodes_[root].code->source, 0,
                                             "maximum template parse depth exceeded (possible recursion)");
        const Cursor cursor = stack.back();
        const auto unit = nodes_[cursor.node].code;
        if (cursor.slot == unit->slots.size()) {
            stack.pop_back(); active_.pop_back();
            continue;
        }
        stack.back().slot = cursor.slot + 1;
        const auto slot = unit->slots[cursor.slot];
        if (slot.kind == rt::TemplateSlotKind::Metadata) continue;
        if (!prepare_slot(cursor.node, cursor.slot)) return false;
        if (nodes_[cursor.node].slot_state[cursor.slot] != 1) continue;
        const auto next = nodes_[cursor.node].children[cursor.slot];
        stack.push_back({next, 0}); active_.push_back(next);
    }
    return true;
}

bool Invocation::prepare(std::string_view source, const fs::path& path,
                         bool require_content, bool source_is_page) {
    if (add(source, path, {}, source_is_page) == none) return false;
    if (!prepare_nodes(0)) return false;
    require_content_ = require_content;
    if (require_content && static_contents_ == 0 && lazy_input_slots_ == 0 && lazy_content_slots_ == 0)
        return reject(path, source, 0, "templated tracked items must execute exactly one @content; add @content through the template/input graph or omit the tracked template field");
    return true;
}

const char* Invocation::insert_thunk(void* context, std::uint16_t slot, std::string* text) {
    auto* self = static_cast<Invocation*>(context);
    if (self->insert_slot(slot, *text)) return nullptr;
    self->slot_failed_ = true;
    return "template-slot-failure";
}

bool Invocation::insert_slot(std::uint16_t slot_index, std::string& text) {
    if (current_node_ >= nodes_.size()) return false;
    if (slot_index >= nodes_[current_node_].code->slots.size()) return false;
    if (slot_index >= nodes_[current_node_].slot_state.size()) return false;
    const auto pending_state = nodes_[current_node_].slot_state[slot_index];
    if (pending_state == 5) {
        if (!resolve_input_slot(current_node_, slot_index, true)) return false;
    } else if (pending_state == 6) {
        if (!resolve_content_slot(current_node_, slot_index)) return false;
    }
    // Runtime slot resolution may append child nodes; re-fetch parent.
    auto& parent = nodes_[current_node_];
    const auto& slot = parent.code->slots[slot_index];
    for (const auto& path : parent.slot_absent[slot_index]) observer_.presence(path, false, {});
    if (slot.kind == rt::TemplateSlotKind::Content) {
        ++executed_contents_;
        if (executed_contents_ > 1)
            return reject(parent.code->path, parent.code->source, slot.offset,
                          "@content may be executed exactly once for a templated tracked item", false);
    }
    if (!parent.slot_dependency[slot_index].empty())
        result_.dependencies.insert(parent.slot_dependency[slot_index]);
    const auto state = parent.slot_state[slot_index];
    if (state == 2)
        return reject(parent.code->path, parent.code->source, slot.offset,
                      parent.slot_error[slot_index], false);
    if (state == 3) { text.clear(); return true; }
    if (state != 1) return false;
    const auto child_index = parent.children[slot_index];
    const bool scope_input = slot.kind != rt::TemplateSlotKind::Content;
    const bool restore_scope = scope_input && nodes_[child_index].code->declares_template_variables;
    std::vector<rt::Value> saved_globals;
    if (restore_scope) saved_globals = template_globals_;
    if (!execute_node(child_index)) return false;
    if (restore_scope) {
        sync_template_globals();
        for (std::size_t i = 0; i < saved_globals.size() && i < template_globals_.size(); ++i)
            template_globals_[i] = std::move(saved_globals[i]);
        for (std::size_t i = saved_globals.size(); i < template_globals_.size(); ++i)
            template_globals_[i] = rt::Value{};
    }
    text = nodes_[child_index].output;
    return true;
}

const char* Invocation::resolve_path_thunk(void* context, std::uint16_t slot_index, std::string* text) {
    auto* self = static_cast<Invocation*>(context);
    if (self->current_node_ >= self->nodes_.size()) return "template path slot context";
    auto& node = self->nodes_[self->current_node_];
    if (slot_index >= node.code->slots.size() || slot_index >= node.lazy_path.size() ||
        !node.lazy_path[slot_index]) return "template path slot";
    const auto& slot = node.code->slots[slot_index];
    std::string selected;
    for (std::size_t k = 0; k < slot.name.size();) {
        if (slot.name.compare(k, 2, "$[") != 0) { selected += slot.name[k++]; continue; }
        const auto end = slot.name.find(']', k + 2);
        if (end == std::string::npos) {
            self->slot_failed_ = true;
            self->reject(node.code->path, node.code->source, slot.offset,
                         "NIFT_VM_TEMPLATES internal failure: invalid path slot", false);
            return "template-path-failure";
        }
        std::string value;
        if (!self->binding(slot.name.substr(k + 2, end - k - 2), value)) {
            self->slot_failed_ = true;
            self->reject(node.code->path, node.code->source, slot.offset,
                         "NIFT_VM_TEMPLATES refused: template-binding-value-unadmitted", false);
            return "template-path-failure";
        }
        if (value.find_first_of(std::string("\0\x1f", 2)) != std::string::npos) {
            self->slot_failed_ = true;
            self->reject(node.code->path, node.code->source, slot.offset,
                         "NIFT_VM_TEMPLATES refused: template-binding-control-byte", false);
            return "template-path-failure";
        }
        selected += value;
        k = end + 1;
    }
    std::string resolved;
    std::string error;
    if (!self->resolve_path(selected, resolved, error)) {
        self->slot_failed_ = true;
        self->reject(node.code->path, node.code->source, slot.offset, error, false);
        return "template-path-failure";
    }
    node.values[slot_index] = std::move(resolved);
    node.lazy_path[slot_index] = 0;
    *text = node.values[slot_index];
    return nullptr;
}

bool Invocation::execute_node(std::size_t index) {
    slot_failed_ = false;
    if (execution_stack_.size() >= 65) {
        reject(nodes_[index].code->path, nodes_[index].code->source, 0,
               "maximum template parse depth exceeded (possible recursion)", false);
        return false;
    }
    execution_stack_.push_back(index);
    struct ExecutionGuard {
        std::vector<std::size_t>& stack;
        ~ExecutionGuard() { stack.pop_back(); }
    } execution_guard{execution_stack_};
    auto& node = nodes_[index];
    node.output.clear();
    rt::TemplateOutputState output_state;
    rt::VmOptions options;
    options.host_env = &services_;
    options.environment = &environment_;
    options.source_map = &node.code->source_map;
    options.template_values = &node.values;
    options.template_output = &output_state;
    options.template_insert = &Invocation::insert_thunk;
    options.template_insert_context = this;
    options.template_path = &Invocation::resolve_path_thunk;
    options.template_path_context = this;
    options.template_path_slots = &node.lazy_path;
    options.template_globals = &template_globals_;
    const auto previous_node = current_node_;
    current_node_ = index;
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
    current_node_ = previous_node;
    if (run.reason == rt::StopReason::None) return true;
    if (slot_failed_) return false;
    reject(node.code->path, node.code->source, node.code->display_offset(run.offset),
           run.reason == rt::StopReason::Internal ? "NIFT_VM_TEMPLATES internal failure: " + run.message : run.message,
           false);
    failure.vm = std::move(run);
    return false;
}

bool Invocation::execute() {
    // Admission is complete before page attribution or any VM/Host expression;
    // child templates execute at their lexical @content/@input site so
    // host-observation and error ordering match the legacy renderer.
    template_globals_.clear();
    sync_template_globals();
    if (!execute_node(0)) return false;
    if (require_content_ && executed_contents_ != 1)
        return reject(nodes_[0].code->path, nodes_[0].code->source, 0,
                      "templated tracked items must execute exactly one @content; add @content through the template/input graph or omit the tracked template field",
                      false);
    result_.content_count = executed_contents_;
    result_.content_used = executed_contents_ != 0;
    result_.output = std::move(nodes_.front().output);
    return true;
}

} // namespace nift::detail::template_vm
