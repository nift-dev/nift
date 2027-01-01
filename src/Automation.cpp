#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC optimize("Os")
#endif
#include "Automation.h"
#include "ProjectInfo.h"
#include "ProjectOwnership.h"
#include "FileSystem.h"
#include "Console.h"
#include <chrono>

namespace fs = std::filesystem;

bool automation_open_project(const fs::path& cwd, ProjectInfo& project, std::string& error) {
    fs::path root = fs::absolute(cwd).lexically_normal();
    while (true) {
        if (filesystem::path_exists(root / ".nift/config.json")) {
            project.root = root;
            if (!project.open_for_tracking_mutations()) { error = "cannot open Nift project at " + root.generic_string(); return false; }
            return true;
        }
        fs::path parent = root.parent_path();
        if (parent == root) break;
        root = parent;
    }
    error = "not a Nift project (no .nift/config.json found from " + fs::absolute(cwd).generic_string() + ")";
    return false;
}

NiftOperationResult automation_build(ProjectInfo& project, const NiftBuildRequest& request) {
    NiftOperationResult r;
    if (project.lightweight_tracking() && !project.open()) { r.ok = false; r.exit_code = 1; r.errors.push_back("could not reopen project for build"); return r; }
    const auto start = std::chrono::steady_clock::now();
    int code = 1;
    console::ScopedQuietBuild quiet;
    switch (request.mode) {
        case NiftBuildRequest::Mode::Updated: code = project.build_all(false, request.explain); break;
        case NiftBuildRequest::Mode::All:     code = project.build_all(true, request.explain); break;
        case NiftBuildRequest::Mode::Repair:  code = project.build_all(true, request.explain, /*repair=*/true); break;
        case NiftBuildRequest::Mode::Names:   code = project.build_names(request.names, true, request.explain); break;
        case NiftBuildRequest::Mode::Auto:
            r.errors.push_back("auto watch build is not available through the synchronous script automation API");
            r.ok = false;
            break;
    }
    r.exit_code = code;
    r.ok = code == 0;
    r.affected = project.last_build_affected;
    r.duration_seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    return r;
}

NiftOperationResult automation_track(ProjectInfo& project, const std::string& name, const std::string& title, const std::string& template_path) {
    NiftOperationResult r;
    if (project.find(name)) { r.ok = false; r.exit_code = 1; r.errors.push_back("already tracking name '" + name + "'"); return r; }
    TrackedInfo info;
    info.name = name;
    info.title = title;
    info.template_path = template_path;
    if (name.empty() || title.empty() || template_path.empty()) { r.ok = false; r.exit_code = 1; r.errors.push_back("name, title and template path must be non-empty"); return r; }
    if (!project_read::valid_tracked_name(name)) { r.ok = false; r.exit_code = 1; r.errors.push_back("tracked name must stay inside the configured content/output directories"); return r; }
    if (project_read::tracking_template_conflicts(project.root, project.config, info)) {
        r.ok = false; r.exit_code = 1;
        r.errors.push_back("tracked template path cannot be the same as its content or output path");
        return r;
    }
    if (project.lightweight_tracking()) {
        TrackedInfo existing; bool found = false; std::size_t total = 0; bool conflict = false, indexed_ok = false;
        const bool looked = project.lightweight_lookup(name, existing, found, &total);
        const bool checked = looked && !found && project.lightweight_conflict(info, conflict, indexed_ok);
        if (found) { r.ok = false; r.exit_code = 1; r.errors.push_back("already tracking name '" + name + "'"); return r; }
        if (checked && indexed_ok) {
            if (conflict) { r.ok = false; r.exit_code = 1; r.errors.push_back("name resolves to a path already managed by another tracked name"); return r; }
            project_read::TrackingMutation mutation;
            mutation.kind = project_read::TrackingMutation::Kind::Add;
            mutation.info = info;
            std::string mutation_error;
            bool unsupported = false;
            if (!project.lightweight_mutate({mutation}, &mutation_error, &unsupported)) {
                if (!unsupported) {
                    r.ok = false; r.exit_code = 1;
                    r.errors.push_back(mutation_error.empty() ? "could not write .nift/tracked.json" : mutation_error);
                    return r;
                }
                if (!project.open()) { r.ok = false; r.exit_code = 1; r.errors.push_back("could not reopen project"); return r; }
            } else {
                const fs::path content = project.content_path(info);
                if (!filesystem::path_exists(content) && !filesystem::write_file(content, "")) { r.ok = false; r.exit_code = 1; r.errors.push_back("could not create tracked content file"); return r; }
                r.ok = true; r.exit_code = 0;
                r.affected.push_back(name);
                return r;
            }
        } else if (!project.open()) { r.ok = false; r.exit_code = 1; r.errors.push_back("could not reopen project"); return r; }
    }
    if (project.conflicts_with_tracked_path(info)) { r.ok = false; r.exit_code = 1; r.errors.push_back("name resolves to a path already managed by another tracked name"); return r; }
    const fs::path content = project.content_path(info);
    const bool had_content = filesystem::path_exists(content);
    if (!had_content && !filesystem::write_file(content, "")) { r.ok = false; r.exit_code = 1; r.errors.push_back("could not create tracked content file"); return r; }
    project.tracked.push_back(std::move(info));
    project.note_tracked_added(project.tracked.back());
    project.invalidate_tracked_index();
    r.ok = project.save_tracking();
    if (!r.ok) {
        project.tracked.pop_back();
        project.clear_pending_tracking_mutations();
        project.invalidate_tracked_index();
        if (!had_content) { std::error_code ec; fs::remove(content, ec); }
    }
    r.exit_code = r.ok ? 0 : 1;
    if (!r.ok) r.errors.push_back("could not write .nift/tracked.json");
    if (r.ok) r.affected.push_back(name);
    return r;
}

NiftOperationResult automation_untrack(ProjectInfo& project, const std::vector<std::string>& names, bool remove_files) {
    NiftOperationResult r;
    if (project.lightweight_tracking()) {
        std::vector<TrackedInfo> targets;
        std::vector<project_read::TrackingMutation> mutations;
        std::vector<std::string> names_touched;
        std::unordered_set<std::string> seen_requested;
        for (const auto& name : names) {
            if (!seen_requested.insert(name).second) continue;
            TrackedInfo value; bool found = false; std::size_t total = 0;
            if (!project.lightweight_lookup(name, value, found, &total)) { r.ok = false; r.exit_code = 1; r.errors.push_back("could not inspect tracking entry"); return r; }
            if (!found) continue;
            targets.push_back(value); names_touched.push_back(name);
            project_read::TrackingMutation mutation;
            mutation.kind = project_read::TrackingMutation::Kind::Remove;
            mutation.info = std::move(value);
            mutations.push_back(std::move(mutation));
        }
        ProjectOwnership ownership(project.root / ".nift/.unfinished");
        const ProjectOwnership::State state = ownership.acquire();
        if (state == ProjectOwnership::State::Live) { r.ok = false; r.exit_code = 1; r.errors.push_back("another build appears to be running; refusing to mutate build state"); return r; }
        if (state == ProjectOwnership::State::Failed) { r.ok = false; r.exit_code = 1; r.errors.push_back("could not acquire the build lock"); return r; }
        if (state == ProjectOwnership::State::Stale) { r.ok = false; r.exit_code = 1; r.errors.push_back("unfinished build detected; run build (it recovers automatically, as build --repair) before changing tracking"); return r; }
        if (remove_files) for (const auto& value : targets) {
            filesystem::remove_owned_file(project.content_path(value));
            filesystem::remove_owned_file(project.output_path(value));
            filesystem::remove_owned_file(project.info_path(value));
            filesystem::remove_owned_file(filesystem::hash_file_path(project.root, project.content_path(value)));
        }
        std::string mutation_error;
        bool unsupported = false;
        const bool mutated = mutations.empty() || project.lightweight_mutate(mutations, &mutation_error, &unsupported);
        if (!mutated && unsupported) {
            ownership.finish();
            if (!project.open()) {
                r.ok = false; r.exit_code = 1; r.errors.push_back("could not reopen project");
                return r;
            }
            goto automation_untrack_full;
        }
        const bool ok = mutated && project.prune_failed_names(names_touched);
        if (ok) ownership.finish();
        r.ok = ok; r.exit_code = ok ? 0 : 1;
        r.affected = std::move(names_touched);
        if (!ok) r.errors.push_back(mutation_error.empty() ? "could not write .nift/tracked.json" : mutation_error);
        return r;
    }
automation_untrack_full:
    ProjectOwnership ownership(project.root / ".nift/.unfinished");
    const ProjectOwnership::State state = ownership.acquire();
    if (state == ProjectOwnership::State::Live) { r.ok = false; r.exit_code = 1; r.errors.push_back("another build appears to be running; refusing to mutate build state"); return r; }
    if (state == ProjectOwnership::State::Failed) { r.ok = false; r.exit_code = 1; r.errors.push_back("could not acquire the build lock"); return r; }
    if (state == ProjectOwnership::State::Stale) { r.ok = false; r.exit_code = 1; r.errors.push_back("unfinished build detected; run build (it recovers automatically, as build --repair) before changing tracking"); return r; }
    for (const auto& name : names) {
        auto it = std::find_if(project.tracked.begin(), project.tracked.end(), [&](const TrackedInfo& info) { return info.name == name; });
        if (it == project.tracked.end()) continue;
        const TrackedInfo value = *it;
        if (remove_files) {
            filesystem::remove_owned_file(project.content_path(value));
            filesystem::remove_owned_file(project.output_path(value));
            filesystem::remove_owned_file(project.info_path(value));
            filesystem::remove_owned_file(filesystem::hash_file_path(project.root, project.content_path(value)));
        }
        project.tracked.erase(it);
        project.note_tracked_removed(value);
        project.invalidate_tracked_index();
        r.affected.push_back(name);
    }
    const bool ok = project.save_tracking() && project.prune_failed_pages();
    if (ok) ownership.finish();
    r.ok = ok; r.exit_code = ok ? 0 : 1;
    if (!ok) r.errors.push_back("could not write .nift/tracked.json");
    return r;
}

std::vector<std::string> automation_status(ProjectInfo& project) {
    std::vector<std::string> out;
    if (project.lightweight_tracking() && !project.open()) return out;
    ProjectInfo::DependencyStatusCache cache;
    for (auto& info : project.tracked) {
        const auto reasons = project.build_reasons(info, &cache);
        if (!reasons.empty()) out.push_back(info.name);
    }
    return out;
}

std::vector<std::string> automation_tracked_names(ProjectInfo& project) {
    std::vector<std::string> out;
    if (project.lightweight_tracking() && !project.open()) return out;
    for (const auto& info : project.tracked) out.push_back(info.name);
    return out;
}