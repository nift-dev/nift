#pragma once
#include "RenderHost.h"
#include <mutex>
#include "ProjectInfo.h"
#include "FileSystem.h"
#include "Environment.h"
#include "ProjectModel.h"
#include "RuntimeJson.h"
#include <cstdlib>
#include <optional>
#include <string>

// RenderHost adapter over ProjectInfo for the CLI. Every method forwards to the
// exact pre-CP1 implementation, so rendering behaviour is unchanged.
class ProjectInfoHost : public RenderHost {
public:
    explicit ProjectInfoHost(ProjectInfo& project) : project_(project) {}
    bool use_render_source_snapshot = false;

    const std::filesystem::path& root() const override { return project_.root; }
    std::string listing_fingerprint(const std::string& key) const override { return project_.listing_fingerprint_cached(key); }
    std::string relative(const std::filesystem::path& path) const override { return project_.relative(path); }
    const std::string& output_dir() const override { return project_.config.output_dir; }
    int build_threads() const override { return project_.config.build_threads; }
    const std::string& platform() const override { return project_.target_; }
    bool strict_values() const override { return project_.config.strict_values; }
    const std::string& template_engine() const override { return project_.config.template_engine; }
    bool optional_content() const override { return project_.config.optional_content; }
    bool site_warning_enabled(const std::string& kind) const override {
        return !project_.config.no_warn.count("all") && !project_.config.no_warn.count(kind);
    }

    std::filesystem::path content_path(const TrackedInfo& info) const override { return project_.content_path(info); }
    std::filesystem::path output_path(const TrackedInfo& info) const override { return project_.output_path(info); }
    std::filesystem::path pagination_output_path(const TrackedInfo& info, std::size_t page) const override {
        return project_.pagination_output_path(info, page);
    }

    bool has_output_context() const override { return true; }
    std::optional<TrackedOutput> tracked_output_path(const std::string& name) const override {
        if (const TrackedInfo* target = project_.lookup_tracked_no_materialize(name)) {
            TrackedOutput out;
            out.path = project_.output_path(*target);
            out.index_page = target->name == "/" || (!target->name.empty() && target->name.back() == '/');
            return out;
        }
        return std::nullopt;
    }

    const std::shared_ptr<const nift::RuntimeValue>* binding(const std::string& name) const override {
        if (name == "project") {
            project_value_ = project_.runtime_project_value();
            return project_value_ ? &project_value_ : nullptr;
        }
        return nullptr;
    }

    bool page_project_metadata(const TrackedInfo& info, nift::RuntimeValue& out, std::string&) const override {
        const auto model = project_.content_model_value();
        if (!model) return false;
        const std::string unavailable;
        const std::string* snapshot = nullptr;
        if (use_render_source_snapshot) {
            const auto source = read_shared_source(content_path(info));
            snapshot = source.content ? source.content : &unavailable;
        }
        json::Document metadata = compute_tracked_metadata(project_.root, project_.config, info, *model,
            nullptr, [this](const auto& path, const auto& bytes) { observe_dependency(path, bytes); }, snapshot);
        if (!model->errors.empty()) metadata["_error"] = json::Document(model->errors.front());
        out = nift::runtime_from_json(metadata);
        return true;
    }

    static std::string page_ref_of(const std::string& name) { return std::string("\x1fnift:page:") + name; }

    bool page_ref_for(const std::string& name, std::string& ref) const override {
        const auto hi = project_.hierarchy_index();
        if (!hi || hi->index_of(name) == HierarchyIndex::NO_PARENT) return false;
        ref = page_ref_of(name);
        return true;
    }

    bool resolve_page_member(const std::string& page_name, const std::string& member,
                             nift::RuntimeValue& out, std::string&) const override {
        // Intrinsic page metadata (page.name, page.title, page.path, ...) does
        // not depend on the hierarchy index. Handle it before constructing the
        // index and before recording a hierarchy dependency; otherwise every
        // template that uses page.name (the ordinary per-page data lookup)
        // becomes a hierarchy consumer and an unrelated add/remove invalidates
        // the entire site.
        const TrackedInfo* intrinsic_info = project_.lookup_tracked_no_materialize(page_name);
        if (!intrinsic_info) return false;
        if (member == "name" || member == "title" || member == "path" || member == "output_path" ||
            member == "url" || member == "type" || member == "metadata" || member == "content") {
            const TrackedInfo& info = *intrinsic_info;
            if (member == "name") { out = nift::RuntimeValue(info.name); return true; }
            if (member == "title") { out = nift::RuntimeValue(info.title); return true; }
            if (member == "type") { out = info.type_value() ? nift::RuntimeValue(*info.type_value()) : nift::RuntimeValue(nullptr); return true; }
            const auto source = project_read::content_path_of(project_.root, project_.config, info);
            const auto output = project_read::output_path_of(project_.root, project_.config, info);
            if (member == "path") { out = nift::RuntimeValue(project_read::relative_of(project_.root, source)); return true; }
            if (member == "output_path") { out = nift::RuntimeValue(project_read::relative_of(project_.root, output)); return true; }
            if (member == "url") { out = nift::RuntimeValue("/" + project_read::relative_of(project_.root, output).substr(project_.config.output_dir.size())); return true; }
            if (member == "content") { out = nift::RuntimeValue(filesystem::file_exists(source) ? filesystem::read_file(source) : std::string{}); return true; }
            if (member == "metadata") {
                const auto model = project_.content_model_value();
                json::Document meta = model
                    ? compute_tracked_metadata(project_.root, project_.config, info, *model)
                    : json::Document::make_object();
                out = nift::runtime_from_json(meta);
                return true;
            }
        }
        const auto hi = project_.hierarchy_index();
        if (!hi) return false;
        const std::size_t idx = hi->index_of(page_name);
        if (idx == HierarchyIndex::NO_PARENT) return false;
        if (member == "parent") {
            const std::size_t p = hi->parent_index(idx);
            out = p == HierarchyIndex::NO_PARENT ? nift::RuntimeValue(nullptr) : nift::RuntimeValue(page_ref_of(project_.tracked[p].name));
            return true;
        }
        if (member == "children" || member == "ancestors" || member == "descendants" || member == "siblings") {
            std::vector<std::size_t> list;
            if (member == "children") {
                if (const auto* c = hi->children(idx)) list = *c;
            } else if (member == "siblings") {
                const std::size_t p = hi->parent_index(idx);
                if (p != HierarchyIndex::NO_PARENT)
                    if (const auto* c = hi->children(p)) for (const auto ch : *c) if (ch != idx) list.push_back(ch);
            } else if (member == "ancestors") {
                // Top-down (root first, immediate parent last): the natural
                // breadcrumb order, excluding self.
                std::vector<std::size_t> chain;
                std::size_t p = hi->parent_index(idx);
                while (p != HierarchyIndex::NO_PARENT) { chain.push_back(p); p = hi->parent_index(p); }
                for (auto it = chain.rbegin(); it != chain.rend(); ++it) list.push_back(*it);
            } else { // descendants: pre-order DFS over tracked-ordered children
                std::vector<std::size_t> stack;
                if (const auto* c = hi->children(idx)) stack.assign(c->rbegin(), c->rend());
                while (!stack.empty()) {
                    const std::size_t cur = stack.back(); stack.pop_back();
                    list.push_back(cur);
                    if (const auto* cc = hi->children(cur))
                        for (auto it = cc->rbegin(); it != cc->rend(); ++it) stack.push_back(*it);
                }
            }
            out = nift::RuntimeValue::make_array();
            out.array.reserve(list.size());
            for (const auto i : list) out.array.emplace_back(page_ref_of(project_.tracked[i].name));
            return true;
        }
        return false;
    }

    std::optional<std::string> output_owner(const std::filesystem::path& canonical_path) const override {
        return project_.output_owner(canonical_path);
    }

    std::vector<std::filesystem::path> page_member_sources(const std::string& page_name, const std::string& member) const override {
        std::vector<std::filesystem::path> sources;
        if (member != "content" && member != "metadata") return sources;
        const TrackedInfo* info_ptr = project_.find(page_name);
        if (!info_ptr) return sources;
        const TrackedInfo& info = *info_ptr;
        sources.push_back(project_read::content_path_of(project_.root, project_.config, info));
        if (member == "metadata") {
            if (info.frontmatter_value()) sources.push_back((project_.root / *info.frontmatter_value()).lexically_normal());
            for (const auto& file : project_.config.schema_files) sources.push_back((project_.root / file).lexically_normal());
            for (const auto& file : project_.config.taxonomy_files) sources.push_back((project_.root / file).lexically_normal());
        }
        return sources;
    }

    bool is_contract_name(const std::string& name) const override {
        return project_.config.contracts.count(name) != 0;
    }
    const std::string* contract_source(const std::string& name) const override {
        const auto it = project_.config.contracts.find(name);
        return it == project_.config.contracts.end() ? nullptr : &it->second;
    }

    HostSource read_shared_source(const std::filesystem::path& path) const override {
        if (!page_content_path.empty()) {
            // Exact path identity only: no per-read allocation/syscalls on
            // shared templates/data. A different spelling safely falls back to
            // the project cache (correctness unchanged).
            const bool is_page_content = path == page_content_path;
            if (is_page_content) {
                std::lock_guard<std::mutex> lock(page_content_mutex);
                if (!page_content_buffer) {
                    filesystem::DependencyStatus status;
                    const bool capture_status = observe_dependencies && capture_observation_status;
                    if (capture_status) status = filesystem::dependency_status(path);
                    auto bytes = filesystem::read_file_checked(path);
                    if (!bytes) return {nift::HostStatus::NotFound, nullptr, ""};
                    page_content_buffer = std::make_unique<const std::string>(std::move(*bytes));
                    if (observe_dependencies)
                        observe_dependency_hash(path, filesystem::hash_bytes(*page_content_buffer),
                                                capture_status ? &status : nullptr);
                }
                return {nift::HostStatus::Found, page_content_buffer.get(), ""};
            }
        }
        const std::string* content = project_.read_shared_source(path);
        if (content == nullptr) return {nift::HostStatus::NotFound, nullptr, ""};
        if (observe_dependencies) {
            filesystem::DependencyStatus status;
            const bool have_status = project_.observed_source_status(content, status);
            observe_dependency_hash(path, project_.observed_source_hash(content), have_status ? &status : nullptr);
        }
        return {nift::HostStatus::Found, content, ""};
    }
    std::shared_ptr<const json::Document> read_shared_json(const std::filesystem::path& path,
                                                           std::string& error) const override {
        auto value = project_.read_shared_json(path, error);
        if (value && observe_dependencies) {
            if (auto bytes = project_.read_shared_source(path)) {
                filesystem::DependencyStatus status;
                const bool have_status = project_.observed_source_status(bytes, status);
                observe_dependency_hash(path, project_.observed_source_hash(bytes), have_status ? &status : nullptr);
            }
        }
        return value;
    }
    std::shared_ptr<const nift::RuntimeValue> read_shared_runtime_json(
        const std::filesystem::path& path, std::string& error) const override {
        auto value = project_.read_shared_runtime_json(path, error);
        if (value && observe_dependencies) {
            if (auto bytes = project_.read_shared_source(path)) {
                filesystem::DependencyStatus status;
                const bool have_status = project_.observed_source_status(bytes, status);
                observe_dependency_hash(path, project_.observed_source_hash(bytes), have_status ? &status : nullptr);
            }
        }
        return value;
    }

    bool source_exists(const std::filesystem::path& path) const override { return filesystem::path_exists(path); }
    bool source_readable(const std::filesystem::path& path) const override { return filesystem::file_readable(path); }

    // The current page's content source is read once per page attempt and is
    // not a shared template/data dependency. Keep it in this per-page host
    // rather than filling the build-wide shared_source_cache with every unique
    // page body (a major full-build RSS contributor at tens of millions of
    // pages). Templates and shared data continue to use the project cache.
    std::filesystem::path page_content_path;
    mutable std::mutex page_content_mutex;
    mutable std::unique_ptr<const std::string> page_content_buffer;
    std::map<std::string,std::string> build_environment;
    nift::HostResult environment(const std::string& name) const override {
        auto found=build_environment.find(name);
        if(found!=build_environment.end()) return {nift::HostStatus::Found,found->second,{}};
        if (const char* value = std::getenv(name.c_str()))
            return {nift::HostStatus::Found, std::string(value), ""};
        return {nift::HostStatus::NotFound, "", ""};
    }
    bool environment_snapshot(nift::RuntimeValue& out, std::string& error) const override { if(!nift_environment::process_snapshot(out, error)) return false; for(const auto& value:build_environment) out[value.first]=value.second; return true; }

private:
    ProjectInfo& project_;
    mutable std::shared_ptr<const nift::RuntimeValue> project_value_;
};
