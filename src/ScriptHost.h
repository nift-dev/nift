#pragma once
#include "RenderHost.h"
#include "Types.h"
#include "HierarchyIndex.h"
#include "ProjectRead.h"
#include "ProjectModel.h"
#include "RuntimeJson.h"
#include "FileSystem.h"
#include "Json.h"
#include "Environment.h"
#include <cstdlib>
#include <filesystem>
#include <string>
#include <optional>
#include <mutex>
#include <memory>
#include <unordered_map>

namespace fs = std::filesystem;

// Shared standalone-script render host used by direct script execution, the Nift
// shell, `nift eval` and the v4.4 build-hook runner. Resolves the nearest Nift project at
// or above its root and exposes the read-only project model on demand.
class ScriptRenderHost final : public RenderHost {
public:
    explicit ScriptRenderHost(fs::path root, std::string target = "native")
        : root_(fs::absolute(std::move(root)).lexically_normal()), search_root_(root_), target_(std::move(target)) {}
    // Project-root discovery only checks marker existence and is safe to call
    // at Parser construction. Full config/tracking loading is deferred until
    // a project-model operation is actually requested: automation scripts
    // that only call track()/untrack() must not materialise a multi-million
    // entry registry just to construct the host.
    void ensure_project_root() const {
        std::call_once(project_root_flag_, [this] {
            fs::path probe = search_root_;
            while (!probe.empty()) {
                if (filesystem::path_exists(probe / ".nift/config.json") &&
                    filesystem::path_exists(probe / ".nift/tracked.json")) {
                    root_ = probe; project_root_found_ = true; return;
                }
                auto parent = probe.parent_path();
                if (parent == probe) break;
                probe = parent;
            }
        });
    }
    void ensure_project_loaded() const {
        ensure_project_root();
        std::call_once(project_load_flag_, [this] {
            if (!project_root_found_) return;
            Config c; std::vector<TrackedInfo> t; std::string e;
            if (project_read::load_config(root_, c, e) && project_read::load_tracking(root_, c, t, e)) {
                config_ = std::move(c); tracked_ = std::move(t); project_found_ = true;
            }
        });
    }
    const fs::path& root() const override { ensure_project_root(); return root_; }
    std::string relative(const fs::path& p) const override { ensure_project_root(); std::error_code ec; auto r=fs::relative(p,root_,ec); return ec?p.generic_string():r.generic_string(); }
    const std::string& output_dir() const override { static const std::string empty; return empty; }
    int build_threads() const override { return 1; }
    const std::string& platform() const override { return target_; }
    fs::path content_path(const TrackedInfo&) const override { return {}; }
    fs::path output_path(const TrackedInfo&) const override { return {}; }
    fs::path pagination_output_path(const TrackedInfo&,std::size_t) const override { return {}; }
    bool has_output_context() const override { return false; }
    std::optional<TrackedOutput> tracked_output_path(const std::string&) const override { return std::nullopt; }
    const std::shared_ptr<const nift::RuntimeValue>* binding(const std::string& name) const override {
        if (name == "project") {
            ensure_project_loaded();
            if (project_found_) {
                if (!project_value_) project_value_ = std::make_shared<const nift::RuntimeValue>(nift::runtime_from_json(*make_project_value(root_, config_, tracked_)));
                return project_value_ ? &project_value_ : nullptr;
            }
        }
        return nullptr;
    }
    bool is_contract_name(const std::string&) const override { return false; }
    const std::string* contract_source(const std::string&) const override { return nullptr; }
    HostSource read_shared_source(const fs::path& p) const override { const std::string key=p.lexically_normal().generic_string();std::lock_guard<std::mutex> lock(source_mutex_);auto found=source_cache_.find(key);if(found!=source_cache_.end()){observe_dependency(p,*found->second);return {nift::HostStatus::Found,found->second.get(),{}};}if(!filesystem::file_exists(p))return {};auto stored=std::make_unique<const std::string>(filesystem::read_file(p));const std::string* content=stored.get();source_cache_.emplace(key,std::move(stored));observe_dependency(p,*content);return {nift::HostStatus::Found,content,{}}; }
    std::shared_ptr<const json::Document> read_shared_json(const fs::path& p,std::string& error) const override { if(!filesystem::file_exists(p)){error="JSON file does not exist";return {};} json::Document parsed; const auto bytes=filesystem::read_file(p);if(!nift_json::parse(bytes,parsed,error))return {};observe_dependency(p,bytes); return std::make_shared<json::Document>(std::move(parsed)); }
    std::shared_ptr<const nift::RuntimeValue> read_shared_runtime_json(const fs::path& p,std::string& error) const override { const std::string key=p.lexically_normal().generic_string();std::lock_guard<std::mutex> lock(runtime_json_mutex_);auto found=runtime_json_cache_.find(key);if(found!=runtime_json_cache_.end()){if(observe_dependencies) observe_dependency_hash(p,runtime_json_hashes_.at(key));return found->second;}if(!filesystem::file_exists(p)){error="JSON file does not exist";return {};}json::Document parsed;const auto bytes=filesystem::read_file(p);if(!nift_json::parse(bytes,parsed,error))return {};observe_dependency(p,bytes);auto value=std::make_shared<const nift::RuntimeValue>(nift::runtime_from_json(parsed));runtime_json_cache_.emplace(key,value);if(observe_dependencies) runtime_json_hashes_[key]=filesystem::hash_bytes(bytes);return value; }
    bool source_exists(const fs::path& p) const override { return filesystem::file_exists(p); }
    bool source_readable(const fs::path& p) const override { return filesystem::file_exists(p); }
    nift::HostResult environment(const std::string& name) const override { const char* v=std::getenv(name.c_str()); return v?nift::HostResult{nift::HostStatus::Found,v,{}}:nift::HostResult{}; }
    bool environment_snapshot(nift::RuntimeValue& out, std::string& error) const override { return nift_environment::process_snapshot(out, error); }
private:
    mutable fs::path root_; const fs::path search_root_; std::string target_ = "native"; mutable std::shared_ptr<const nift::RuntimeValue> project_value_;
    mutable Config config_; mutable std::vector<TrackedInfo> tracked_; mutable bool project_found_ = false;
    mutable bool project_root_found_ = false;
    mutable std::once_flag project_root_flag_;
    mutable std::once_flag project_load_flag_;
    mutable std::once_flag hierarchy_flag_; mutable std::shared_ptr<const HierarchyIndex> hierarchy_;
    mutable std::mutex source_mutex_; mutable std::unordered_map<std::string,std::unique_ptr<const std::string>> source_cache_;
    mutable std::unordered_map<std::string,std::uint64_t> runtime_json_hashes_;
    mutable std::mutex runtime_json_mutex_; mutable std::unordered_map<std::string,std::shared_ptr<const nift::RuntimeValue>> runtime_json_cache_;

    const HierarchyIndex* hierarchy() const {
        ensure_project_loaded();
        std::call_once(hierarchy_flag_, [this] {
            hierarchy_ = std::make_shared<const HierarchyIndex>(HierarchyIndex::build(tracked_));
        });
        return hierarchy_.get();
    }
    static std::string page_ref_of(const std::string& name) { return std::string("\x1fnift:page:") + name; }
public:
    bool page_ref_for(const std::string& name, std::string& ref) const override {
        const HierarchyIndex* hi = hierarchy();
        if (!hi || hi->index_of(name) == HierarchyIndex::NO_PARENT) return false;
        ref = page_ref_of(name);
        return true;
    }
    bool resolve_page_member(const std::string& page_name, const std::string& member,
                             nift::RuntimeValue& out, std::string&) const override {
        const HierarchyIndex* hi = hierarchy();
        if (!hi) return false;
        const std::size_t idx = hi->index_of(page_name);
        if (idx == HierarchyIndex::NO_PARENT) return false;
        const TrackedInfo& info = tracked_[idx];
        if (member == "parent") {
            const std::size_t p = hi->parent_index(idx);
            out = p == HierarchyIndex::NO_PARENT ? nift::RuntimeValue(nullptr) : nift::RuntimeValue(page_ref_of(tracked_[p].name));
            return true;
        }
        if (member == "children" || member == "ancestors" || member == "descendants" || member == "siblings") {
            std::vector<std::size_t> list;
            if (member == "children") { if (const auto* c = hi->children(idx)) list = *c; }
            else if (member == "siblings") { const std::size_t p = hi->parent_index(idx); if (p != HierarchyIndex::NO_PARENT) if (const auto* c = hi->children(p)) for (const auto ch : *c) if (ch != idx) list.push_back(ch); }
            else if (member == "ancestors") { std::vector<std::size_t> chain; std::size_t p = hi->parent_index(idx); while (p != HierarchyIndex::NO_PARENT) { chain.push_back(p); p = hi->parent_index(p); } for (auto it = chain.rbegin(); it != chain.rend(); ++it) list.push_back(*it); }
            else { std::vector<std::size_t> stack; if (const auto* c = hi->children(idx)) stack.assign(c->rbegin(), c->rend()); while (!stack.empty()) { const std::size_t cur = stack.back(); stack.pop_back(); list.push_back(cur); if (const auto* cc = hi->children(cur)) for (auto it = cc->rbegin(); it != cc->rend(); ++it) stack.push_back(*it); } }
            out = nift::RuntimeValue::make_array();
            out.array.reserve(list.size());
            for (const auto i : list) out.array.emplace_back(page_ref_of(tracked_[i].name));
            return true;
        }
        if (member == "name") { out = nift::RuntimeValue(info.name); return true; }
        if (member == "title") { out = nift::RuntimeValue(info.title); return true; }
        if (member == "type") { out = info.type_value() ? nift::RuntimeValue(*info.type_value()) : nift::RuntimeValue(nullptr); return true; }
        if (member == "path" || member == "output_path" || member == "url" || member == "content") {
            const auto source = project_read::content_path_of(root_, config_, info);
            const auto output = project_read::output_path_of(root_, config_, info);
            if (member == "path") { out = nift::RuntimeValue(project_read::relative_of(root_, source)); return true; }
            if (member == "output_path") { out = nift::RuntimeValue(project_read::relative_of(root_, output)); return true; }
            if (member == "url") { out = nift::RuntimeValue("/" + project_read::relative_of(root_, output).substr(config_.output_dir.size())); return true; }
            out = nift::RuntimeValue(filesystem::file_exists(source) ? filesystem::read_file(source) : std::string{});
            return true;
        }
        if (member == "metadata") { out = nift::RuntimeValue::make_object(); return true; }
        return false;
    }
};
