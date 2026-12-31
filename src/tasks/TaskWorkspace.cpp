#include "TaskWorkspace.h"
#include "TaskFiles.h"
#include "TaskModel.h"
#include "FileSystem.h"
#include "JsonFile.h"
#include "Proc.h"
#include "Types.h"

#include <algorithm>
#include <cctype>
#include <map>
#include <iostream>
#include <set>
#include <sstream>

namespace fs = std::filesystem;

namespace nift::tasks {

namespace {

bool valid_project_id(const std::string& id) {
    if (id.empty()) return false;
    for (unsigned char c : id) {
        if (c < 0x20 || c == 0x7f) return false;
        if (!(std::isalnum(c) || c == '-' || c == '_' || c == '.')) return false;
    }
    return id != "." && id != "..";
}

std::string sanitize_project_id(const std::string& raw) {
    std::string out;
    for (unsigned char c : raw) {
        if (std::isalnum(c) || c == '-' || c == '_' || c == '.') out.push_back(static_cast<char>(c));
        else if (c == '@' || c == '/') out.push_back('-');
        else out.push_back('-');
    }
    while (!out.empty() && (out.front() == '-' || out.front() == '.')) out.erase(out.begin());
    while (!out.empty() && out.back() == '-') out.pop_back();
    return out;
}

std::string project_relative(const std::string& project_path, const std::string& relative) {
    return project_path.empty() ? relative : project_path + "/" + relative;
}

std::string transform_project_path(const std::string& value, const std::string& project_path,
                                   const std::string& key, std::string& error,
                                   bool allow_exclusion) {
    bool excluded = false;
    std::string body = value;
    if (allow_exclusion && value.size() > 1 && value.front() == '!') {
        excluded = true;
        body = value.substr(1);
    }
    if (body.rfind("${WORKSPACE_ROOT}/", 0) == 0) {
        body = body.substr(std::string("${WORKSPACE_ROOT}/").size());
    } else if (body.find("${WORKSPACE_ROOT}") != std::string::npos) {
        error = "invalid ${WORKSPACE_ROOT} usage in " + key;
        return {};
    } else {
        body = project_relative(project_path, body);
    }
    std::string normalized;
    if (!normalize_relative_pattern(body, normalized)) {
        error = key + " entry '" + value + "' escapes the project root";
        return {};
    }
    if (key == "outputs" && is_private_task_path(normalized)) {
        error = key + " entry '" + value + "' cannot refer to Nift or Git metadata";
        return {};
    }
    return (excluded ? "!" : "") + normalized;
}

void transform_patterns(std::vector<std::string>& patterns, const std::string& project_path,
                        const std::string& key, std::string& error) {
    std::vector<std::string> result;
    for (const auto& item : patterns) {
        const std::string transformed =
            transform_project_path(item, project_path, key, error, true);
        if (!error.empty()) return;
        if (std::find(result.begin(), result.end(), transformed) == result.end())
            result.push_back(transformed);
    }
    patterns = std::move(result);
}

json::Document task_to_json(const TaskDefinition& task) {
    json::Document d = json::Document::make_object();
    if (task.has_command()) d["command"] = task.command;
    if (task.is_script()) d["script"] = task.script;
    json::Document deps = json::Document::make_array();
    for (const auto& dep : task.depends_on) deps.push_back(dep);
    if (!deps.array.empty()) d["dependsOn"] = deps;
    json::Document cdeps = json::Document::make_array();
    for (const auto& dep : task.depends_on_content) cdeps.push_back(dep);
    if (!cdeps.array.empty()) d["dependsOnContent"] = cdeps;
    auto add_patterns = [&](const char* key, const std::vector<std::string>& values) {
        json::Document array = json::Document::make_array();
        for (const auto& item : values) array.push_back(item);
        if (!array.array.empty()) d[key] = array;
    };
    add_patterns("inputs", task.inputs);
    add_patterns("outputs", task.outputs);
    if (!task.cwd.empty()) d["cwd"] = task.cwd;
    auto add_strings = [&](const char* key, const std::vector<std::string>& values) {
        json::Document array = json::Document::make_array();
        for (const auto& item : values) array.push_back(item);
        if (!array.array.empty()) d[key] = array;
    };
    add_strings("args", task.args);
    if (!task.env.empty()) {
        json::Document env = json::Document::make_object();
        for (const auto& item : task.env) env[item.first] = item.second;
        d["env"] = env;
    }
    add_strings("envInputs", task.env_inputs);
    if (task.cache) d["cache"] = true;
    if (!task.portable) d["portable"] = false;
    if (!task.description.empty()) d["description"] = task.description;
    add_strings("toolchain", task.toolchain);
    add_strings("toolchains", task.toolchain_refs);
    add_strings("externalInputs", task.external_inputs);
    add_strings("exclusiveResources", task.exclusive_resources);
    json::Document resources = json::Document::make_object();
    resources["cpu"] = task.resources.cpu;
    resources["memoryMb"] = static_cast<double>(task.resources.memory_mb);
    for (const auto& item : task.resources.named)
        resources[item.first] = static_cast<double>(item.second);
    d["resources"] = resources;
    return d;
}

bool apply_task_override(const TaskDefinition& base, const json::Document& override_doc,
                         const std::string& task_name, const ::Config& config,
                         TaskDefinition& out, std::string& error) {
    (void)config;
    if (!override_doc.is_object()) {
        error = "project task override '" + task_name + "' must be an object";
        return false;
    }
    static const std::set<std::string> allowed = {
        "command", "script", "dependsOn", "dependsOnContent", "inputs", "outputs",
        "cwd", "args", "env", "envInputs", "cache", "portable", "description",
        "resources", "toolchain", "toolchains", "externalInputs", "exclusiveResources",
        "exclusive"
    };
    for (const auto& entry : override_doc.object) {
        if (!allowed.count(entry.first)) {
            error = "project task override '" + task_name + "' has unknown key '" + entry.first + "'";
            return false;
        }
    }
    json::Document merged = task_to_json(base);
    for (const auto& entry : override_doc.object) {
        bool replaced = false;
        for (auto& existing : merged.object) {
            if (existing.first == entry.first) {
                existing.second = entry.second;
                replaced = true;
                break;
            }
        }
        if (!replaced) merged.object.emplace_back(entry.first, entry.second);
    }
    if (!detail::parse_task_definition(task_name, merged, out, error)) return false;
    return true;
}

struct DiscoveredProject {
    std::string id;
    std::string path;
    std::vector<std::string> dependency_ids;
    std::string metadata_file;
    std::string package_name;
    std::string package_manager;
};

std::string trim_copy(std::string value) {
    while (!value.empty() && (value.back() == '\r' || value.back() == '\n' ||
                              value.back() == ' ' || value.back() == '\t'))
        value.pop_back();
    std::size_t start = 0;
    while (start < value.size() && (value[start] == ' ' || value[start] == '\t')) ++start;
    return value.substr(start);
}

std::vector<std::string> read_pnpm_workspace_patterns(const fs::path& root) {
    std::vector<std::string> patterns;
    const auto text = filesystem::read_file_checked(root / "pnpm-workspace.yaml");
    if (!text) return patterns;
    std::istringstream in(*text);
    std::string line;
    bool in_packages = false;
    while (std::getline(in, line)) {
        const std::string trimmed = trim_copy(line);
        if (trimmed.empty() || trimmed[0] == '#') continue;
        if (trimmed.rfind("packages:", 0) == 0) { in_packages = true; continue; }
        if (in_packages) {
            if (trimmed.rfind("-", 0) == 0) {
                std::string item = trim_copy(trimmed.substr(1));
                if (item.size() >= 2 &&
                    ((item.front() == '\'' && item.back() == '\'') ||
                     (item.front() == '"' && item.back() == '"')))
                    item = item.substr(1, item.size() - 2);
                item = trim_copy(item);
                if (!item.empty()) patterns.push_back(item);
            } else if (!line.empty() && line[0] != ' ' && line[0] != '\t') {
                in_packages = false;
            }
        }
    }
    return patterns;
}

bool read_js_workspace_patterns(const fs::path& root, std::vector<std::string>& patterns,
                                std::string& error) {
    json::Document package;
    std::string parse_error;
    if (load_json_file(root / "package.json", package, parse_error) &&
        package.is_object() && package.has("workspaces")) {
        const auto& workspaces = package["workspaces"];
        if (workspaces.is_array()) {
            for (const auto& item : workspaces.array) {
                if (!item.is_string() || item.string.empty()) {
                    error = "package.json workspaces entries must be strings";
                    return false;
                }
                patterns.push_back(item.string);
            }
        } else if (workspaces.is_object() && workspaces.has("packages") &&
                   workspaces["packages"].is_array()) {
            for (const auto& item : workspaces["packages"].array) {
                if (!item.is_string() || item.string.empty()) {
                    error = "package.json workspaces.packages entries must be strings";
                    return false;
                }
                patterns.push_back(item.string);
            }
        } else {
            error = "package.json workspaces must be an array or an object with packages";
            return false;
        }
    }
    const auto pnpm_patterns = read_pnpm_workspace_patterns(root);
    for (const auto& pattern : pnpm_patterns)
        if (std::find(patterns.begin(), patterns.end(), pattern) == patterns.end())
            patterns.push_back(pattern);
    return true;
}

std::vector<std::string> expand_project_patterns(const fs::path& root,
                                                 const std::vector<std::string>& patterns) {
    std::set<std::string> found;
    std::error_code ec;
    for (const auto& raw_pattern : patterns) {
        std::string pattern = raw_pattern;
        if (!pattern.empty() && pattern.back() == '/' && pattern.size() > 1) pattern.pop_back();
        if (!pattern_has_wildcard(pattern)) {
            fs::path candidate = root / pattern;
            if (fs::is_directory(candidate, ec)) {
                const std::string relative = fs::relative(candidate, root, ec).generic_string();
                if (!ec && !relative.empty()) found.insert(relative);
            }
            continue;
        }
        const auto segments = [&]() {
            std::vector<std::string> parts;
            std::size_t start = 0;
            while (start <= pattern.size()) {
                const std::size_t slash = pattern.find('/', start);
                const std::size_t end = slash == std::string::npos ? pattern.size() : slash;
                if (end > start) parts.push_back(pattern.substr(start, end - start));
                if (slash == std::string::npos) break;
                start = slash + 1;
            }
            return parts;
        }();
        fs::path prefix;
        for (const auto& segment : segments) {
            if (pattern_has_wildcard(segment)) break;
            prefix /= segment;
        }
        const fs::path base = prefix.empty() ? root : (root / prefix);
        if (!fs::is_directory(base, ec)) continue;
        fs::recursive_directory_iterator it(base, fs::directory_options::skip_permission_denied, ec), end;
        if (ec) continue;
        for (; !ec && it != end; it.increment(ec)) {
            const auto status = it->symlink_status(ec);
            if (fs::is_directory(status) && !fs::is_symlink(status)) {
                const std::string filename = it->path().filename().string();
                if (filename == ".git" || filename == ".nift" || filename == "node_modules") {
                    it.disable_recursion_pending();
                    continue;
                }
            }
            if (!fs::is_directory(status)) continue;
            const std::string relative = fs::relative(it->path(), root, ec).generic_string();
            if (ec || relative.empty() || relative.rfind("..", 0) == 0) continue;
            if (match_relative_pattern(pattern, relative)) found.insert(relative);
        }
    }
    return std::vector<std::string>(found.begin(), found.end());
}

std::string detect_package_manager(const fs::path& root) {
    std::error_code ec;
    if (fs::exists(root / "pnpm-lock.yaml", ec)) return "pnpm";
    if (fs::exists(root / "yarn.lock", ec)) return "yarn";
    if (fs::exists(root / "bun.lockb", ec) || fs::exists(root / "bun.lock", ec)) return "bun";
    return "npm";
}

bool valid_script_name(const std::string& name) {
    if (name.empty()) return false;
    for (unsigned char c : name) {
        if (!(std::isalnum(c) || c == ':' || c == '_' || c == '-' || c == '.')) return false;
    }
    return true;
}

bool parse_project_file(const fs::path& path, const std::string& path_id,
                        DiscoveredProject& project, json::Document& tasks_override,
                        std::string& error) {
    project.id = path_id;
    tasks_override = json::Document::make_object();
    if (!filesystem::path_exists(path)) return true;
    json::Document d;
    std::string parse_error;
    if (!load_json_file(path, d, parse_error) || !d.is_object()) {
        error = "invalid project configuration '" + path.generic_string() + "'" +
                (parse_error.empty() ? "" : " (" + parse_error + ")");
        return false;
    }
    static const std::set<std::string> allowed = {"id", "dependsOn", "tasks", "packageManager"};
    for (const auto& entry : d.object) {
        if (!allowed.count(entry.first)) {
            error = "project configuration has unknown key '" + entry.first + "'";
            return false;
        }
    }
    if (d.has("id")) {
        if (!d["id"].is_string() || !valid_project_id(d["id"].string)) {
            error = "project id must be a non-empty identifier";
            return false;
        }
        project.id = d["id"].string;
    }
    if (d.has("dependsOn")) {
        if (!d["dependsOn"].is_array()) {
            error = "project dependsOn must be an array of project ids";
            return false;
        }
        for (const auto& item : d["dependsOn"].array) {
            if (!item.is_string() || !valid_project_id(item.string)) {
                error = "project dependsOn entries must be valid project ids";
                return false;
            }
            project.dependency_ids.push_back(item.string);
        }
    }
    if (d.has("packageManager")) {
        if (!d["packageManager"].is_string() || d["packageManager"].string.empty()) {
            error = "project packageManager must be a non-empty string";
            return false;
        }
        project.package_manager = d["packageManager"].string;
    }
    if (d.has("tasks")) {
        if (!d["tasks"].is_object()) {
            error = "project tasks must be an object";
            return false;
        }
        tasks_override = d["tasks"];
    }
    return true;
}

} // namespace

bool expand_workspace_tasks(const fs::path& root, ::Config& config, std::string& error) {
    config.workspace_projects.clear();
    if (!config.workspace.enabled) return true;
    if (!error.empty()) error.clear();

    std::vector<std::string> patterns = config.workspace.project_patterns;
    if (!config.workspace.adapter.empty() && patterns.empty()) {
        if (!read_js_workspace_patterns(root, patterns, error)) return false;
    }
    if (patterns.empty()) {
        error = "workspace has no project patterns";
        return false;
    }
    std::vector<std::string> paths = expand_project_patterns(root, patterns);
    if (paths.empty()) {
        error = "workspace discovery found no projects";
        return false;
    }
    const std::string package_manager = detect_package_manager(root);
    std::vector<DiscoveredProject> projects;
    std::map<std::string, json::Document> overrides_by_path;
    std::set<std::string> seen_ids;
    std::map<std::string, std::string> package_name_to_id;
    for (const auto& relative : paths) {
        DiscoveredProject project;
        project.path = relative;
        project.package_manager = package_manager;
        std::string path_id = sanitize_project_id(fs::path(relative).filename().string());
        if (!valid_project_id(path_id)) {
            error = "cannot derive a valid project id from path '" + relative + "'";
            return false;
        }
        const fs::path package_file = root / relative / "package.json";
        if (config.workspace.adapter == "js" && filesystem::path_exists(package_file)) {
            json::Document package;
            std::string package_error;
            if (load_json_file(package_file, package, package_error) && package.is_object()) {
                if (package.has("name") && package["name"].is_string() && !package["name"].string.empty()) {
                    project.package_name = package["name"].string;
                    const std::string candidate = sanitize_project_id(project.package_name);
                    if (valid_project_id(candidate)) path_id = candidate;
                }
                if (package.has("packageManager") && package["packageManager"].is_string()) {
                    const std::string pm = package["packageManager"].string;
                    if (pm.rfind("pnpm", 0) == 0) project.package_manager = "pnpm";
                    else if (pm.rfind("yarn", 0) == 0) project.package_manager = "yarn";
                    else if (pm.rfind("bun", 0) == 0) project.package_manager = "bun";
                    else if (pm.rfind("npm", 0) == 0) project.package_manager = "npm";
                }
            }
        }
        json::Document overrides;
        const fs::path metadata = root / relative /
            (config.workspace.project_file.empty() ? ".nift/project.json" : config.workspace.project_file);
        project.metadata_file = metadata.lexically_relative(root).generic_string();
        if (!parse_project_file(metadata, path_id, project, overrides, error)) return false;
        if (!valid_project_id(project.id)) {
            error = "project has invalid id '" + project.id + "'";
            return false;
        }
        if (!seen_ids.insert(project.id).second) {
            error = "duplicate project id '" + project.id + "'";
            return false;
        }
        if (!project.package_name.empty()) package_name_to_id[project.package_name] = project.id;
        overrides_by_path[project.path] = overrides;
        projects.push_back(std::move(project));
    }
    std::sort(projects.begin(), projects.end(), [](const DiscoveredProject& a,
                                                   const DiscoveredProject& b) {
        return a.path < b.path;
    });
    for (auto& project : projects) {
        if (!project.package_name.empty() && config.workspace.adapter == "js") {
            json::Document package;
            std::string parse_error;
            const fs::path package_path = root / project.path / "package.json";
            if (load_json_file(package_path, package, parse_error) && package.is_object()) {
                for (const char* key : {"dependencies", "devDependencies", "peerDependencies",
                                        "optionalDependencies"}) {
                    if (!package.has(key) || !package[key].is_object()) continue;
                    for (const auto& dep : package[key].object) {
                        const auto found = package_name_to_id.find(dep.first);
                        if (found == package_name_to_id.end() || found->second == project.id) continue;
                        if (std::find(project.dependency_ids.begin(), project.dependency_ids.end(),
                                      found->second) == project.dependency_ids.end())
                            project.dependency_ids.push_back(found->second);
                    }
                }
            }
        }
        std::sort(project.dependency_ids.begin(), project.dependency_ids.end());
        project.dependency_ids.erase(
            std::unique(project.dependency_ids.begin(), project.dependency_ids.end()),
            project.dependency_ids.end());
    }
    std::map<std::string, const DiscoveredProject*> project_by_id;
    for (const auto& project : projects) project_by_id[project.id] = &project;
    for (const auto& project : projects) {
        for (const auto& dep : project.dependency_ids) {
            if (!project_by_id.count(dep)) {
                error = "project '" + project.id + "' depends on unknown project '" + dep + "'";
                return false;
            }
        }
    }

    struct ProjectTasks {
        std::map<std::string, TaskDefinition> tasks;
    };
    std::map<std::string, ProjectTasks> effective;
    for (const auto& project : projects) {
        const auto& overrides = overrides_by_path.at(project.path);
        std::map<std::string, TaskDefinition> tasks;
        for (const auto& entry : config.workspace.tasks) {
            TaskDefinition base = entry.second;
            if (overrides.has(entry.first)) {
                TaskDefinition overridden;
                if (!apply_task_override(base, overrides[entry.first], entry.first, config,
                                         overridden, error))
                    return false;
                tasks[entry.first] = std::move(overridden);
            } else {
                tasks[entry.first] = std::move(base);
            }
        }
        for (const auto& entry : overrides.object) {
            if (tasks.count(entry.first)) continue;
            TaskDefinition task;
            if (!detail::parse_task_definition(entry.first, entry.second, task, error))
                return false;
            if (task.has_command() == task.is_script()) {
                error = "project task '" + project.id + ":" + entry.first +
                        "' must declare a command or script";
                return false;
            }
            tasks[entry.first] = std::move(task);
        }
        if (config.workspace.adapter == "js" && config.workspace.package_scripts) {
            json::Document package;
            std::string parse_error;
            const fs::path package_path = root / project.path / "package.json";
            if (load_json_file(package_path, package, parse_error) &&
                package.is_object() && package.has("scripts") && package["scripts"].is_object()) {
                for (const auto& script : package["scripts"].object) {
                    if (tasks.count(script.first)) continue;
                    if (!valid_script_name(script.first) || !script.second.is_string()) {
                        error = "unsupported package script name '" + script.first +
                                "' in project '" + project.id + "'";
                        return false;
                    }
                    TaskDefinition task;
                    task.name = script.first;
                    const std::string runner = project.package_manager.empty()
                        ? package_manager : project.package_manager;
                    if (runner == "yarn") task.command = "yarn run " + script.first;
                    else task.command = runner + " run " + script.first;
                    task.inputs = {"package.json"};
                    task.cache = true;
                    task.description = "package script '" + script.first + "'";
                    tasks[script.first] = std::move(task);
                }
            }
        }
        // Resolve input/output sets inside project overrides.
        if (!detail::resolve_task_pattern_sets(tasks, config.input_sets, config.output_sets, error))
            return false;
        effective[project.id].tasks = std::move(tasks);
    }

    // Validate resource declarations against workspace capacities.
    for (const auto& project : projects) {
        for (const auto& entry : effective[project.id].tasks) {
            for (const auto& resource : entry.second.resources.named) {
                const auto found = config.workspace_resource_capacities.find(resource.first);
                const auto root_found = config.resource_capacities.find(resource.first);
                if (found == config.workspace_resource_capacities.end() &&
                    root_found == config.resource_capacities.end()) {
                    error = "task '" + project.id + ":" + entry.first +
                            "' has unknown resource '" + resource.first + "'";
                    return false;
                }
            }
        }
    }

    auto effective_task_exists = [&](const std::string& project_id,
                                     const std::string& name) -> const TaskDefinition* {
        const auto project_found = effective.find(project_id);
        if (project_found == effective.end()) return nullptr;
        const auto found = project_found->second.tasks.find(name);
        return found == project_found->second.tasks.end() ? nullptr : &found->second;
    };

    auto resolve_dependency = [&](const DiscoveredProject& project, const std::string& spec,
                                  const std::string& task_name, bool content_dependency,
                                  std::vector<std::string>& out, std::string& err) -> bool {
        const std::string context = "task '" + project.id + ":" + task_name + "'";
        if (!spec.empty() && spec.front() == '^') {
            const std::string suffix = spec.substr(1);
            if (suffix.empty()) {
                err = context + " has an invalid dependency '" + spec + "'";
                return false;
            }
            if (project.dependency_ids.empty()) return true;
            for (const auto& dep_project : project.dependency_ids) {
                if (!effective_task_exists(dep_project, suffix)) {
                    err = context + " needs task '" + suffix + "' in project '" + dep_project +
                          "', but it is not defined";
                    return false;
                }
                const std::string resolved = dep_project + ":" + suffix;
                if (std::find(out.begin(), out.end(), resolved) == out.end()) out.push_back(resolved);
            }
            return true;
        }
        std::string resolved;
        if (spec.find(':') != std::string::npos) {
            resolved = spec;
        } else if (effective_task_exists(project.id, spec)) {
            resolved = project.id + ":" + spec;
        } else if (config.tasks.count(spec)) {
            resolved = spec;
        } else {
            // Allow forward references to a task in another project if unambiguous.
            int matches = 0;
            for (const auto& other : projects) {
                if (effective_task_exists(other.id, spec)) {
                    resolved = other.id + ":" + spec;
                    ++matches;
                }
            }
            if (matches == 0) {
                err = context + " depends on unknown task '" + spec + "'";
                return false;
            }
            if (matches > 1) {
                err = context + " dependency '" + spec + "' is ambiguous; use project:task";
                return false;
            }
        }
        (void)content_dependency;
        if (std::find(out.begin(), out.end(), resolved) == out.end()) out.push_back(resolved);
        return true;
    };

    std::map<std::string, TaskDefinition> expanded;
    for (const auto& project : projects) {
        WorkspaceProject record;
        record.id = project.id;
        record.path = project.path;
        record.dependency_ids = project.dependency_ids;
        record.metadata_file = project.metadata_file;
        config.workspace_projects.push_back(record);
        for (const auto& entry : effective[project.id].tasks) {
            const TaskDefinition& base = entry.second;
            TaskDefinition task = base;
            const std::string global_name = project.id + ":" + entry.first;
            task.name = global_name;
            task.project_id = project.id;
            task.project_path = project.path;
            task.depends_on.clear();
            task.depends_on_content.clear();
            for (const auto& spec : base.depends_on) {
                std::vector<std::string> resolved;
                if (!resolve_dependency(project, spec, entry.first, false, resolved, error))
                    return false;
                task.depends_on.insert(task.depends_on.end(), resolved.begin(), resolved.end());
            }
            for (const auto& spec : base.depends_on_content) {
                std::vector<std::string> resolved;
                if (!resolve_dependency(project, spec, entry.first, true, resolved, error))
                    return false;
                task.depends_on_content.insert(task.depends_on_content.end(), resolved.begin(),
                                               resolved.end());
            }
            transform_patterns(task.inputs, project.path, "inputs", error);
            if (!error.empty()) return false;
            transform_patterns(task.outputs, project.path, "outputs", error);
            if (!error.empty()) return false;
            if (!task.cwd.empty()) {
                task.cwd = transform_project_path(task.cwd, project.path, "cwd", error, false);
                if (!error.empty()) return false;
            } else {
                task.cwd = project.path;
            }
            if (task.is_script()) {
                task.script = transform_project_path(task.script, project.path, "script", error, false);
                if (!error.empty()) return false;
            }
            if (config.tasks.count(global_name)) {
                error = "workspace task '" + global_name + "' conflicts with an existing task";
                return false;
            }
            expanded[global_name] = std::move(task);
        }
    }
    // Validate all resolved dependency references and detect overlapping outputs.
    for (const auto& entry : expanded) {
        for (const auto& dep : entry.second.depends_on) {
            if (!expanded.count(dep) && !config.tasks.count(dep)) {
                error = "task '" + entry.first + "' depends on unknown task '" + dep + "'";
                return false;
            }
        }
        for (const auto& dep : entry.second.depends_on_content) {
            if (!expanded.count(dep) && !config.tasks.count(dep)) {
                error = "task '" + entry.first + "' depends on unknown task '" + dep + "'";
                return false;
            }
        }
    }
    // Overlapping output ownership across expanded workspace tasks.
    struct OutputOwner { std::string task; std::string body; std::string prefix; };
    std::vector<OutputOwner> ownership;
    auto static_prefix = [](const std::string& pattern) {
        std::size_t start = 0;
        std::string prefix;
        while (start <= pattern.size()) {
            const std::size_t slash = pattern.find('/', start);
            const std::size_t end = slash == std::string::npos ? pattern.size() : slash;
            const std::string segment = pattern.substr(start, end - start);
            if (segment.find('*') != std::string::npos || segment.find('?') != std::string::npos) break;
            if (!prefix.empty()) prefix.push_back('/');
            prefix += segment;
            if (slash == std::string::npos) break;
            start = slash + 1;
        }
        return prefix;
    };
    for (const auto& entry : expanded) {
        for (const auto& pattern : entry.second.outputs) {
            if (pattern_is_exclusion(pattern)) continue;
            const std::string body = pattern_body(pattern);
            const std::string prefix = static_prefix(body);
            for (const auto& other : ownership) {
                if (other.task == entry.first) continue;
                const bool overlaps = [&]() {
                    if (other.prefix.empty() || prefix.empty()) return true;
                    if (other.prefix == prefix) return true;
                    if (other.prefix.rfind(prefix + "/", 0) == 0) return true;
                    if (prefix.rfind(other.prefix + "/", 0) == 0) return true;
                    if (other.body == body) return true;
                    if (other.body == prefix || body == other.prefix) return true;
                    return false;
                }();
                if (overlaps) {
                    error = "overlapping output ownership between tasks '" + other.task +
                            "' and '" + entry.first + "' (" + other.body + ", " + body + ")";
                    return false;
                }
            }
            ownership.push_back(OutputOwner{entry.first, body, prefix});
        }
    }
    for (auto& entry : config.tasks) expanded[entry.first] = std::move(entry.second);
    // Root tasks were moved above; rebuild new map cleanly to avoid partial state.
    std::map<std::string, TaskDefinition> final_tasks;
    for (const auto& entry : expanded) final_tasks[entry.first] = entry.second;
    config.tasks = std::move(final_tasks);
    return true;
}

bool collect_affected_changed_files(const fs::path& root,
                                    const AffectedFilesOptions& options,
                                    std::vector<std::string>& changed,
                                    std::string& error) {
    changed.clear();
    error.clear();
    if (!options.changed_files_path.empty()) {
        std::string contents;
        if (options.changed_files_path == "-") {
            std::ostringstream buffer;
            buffer << std::cin.rdbuf();
            contents = buffer.str();
        } else {
            const auto text = filesystem::read_file_checked(options.changed_files_path);
            if (!text) {
                error = "cannot read changed-files list: " + options.changed_files_path;
                return false;
            }
            contents = *text;
        }
        std::istringstream in(contents);
        std::string line;
        while (std::getline(in, line)) {
            line = trim_copy(line);
            if (line.empty()) continue;
            std::string normalized;
            if (!normalize_relative_pattern(line, normalized)) {
                error = "changed-files entry '" + line + "' must be a relative path";
                return false;
            }
            if (std::find(changed.begin(), changed.end(), normalized) == changed.end())
                changed.push_back(normalized);
        }
        return true;
    }
    auto run_git = [&](const std::vector<std::string>& args, bool allow_failure,
                       std::string& output) -> bool {
        ProcessSpec spec;
        spec.program = "git";
        spec.args = {"-C", root.generic_string()};
        spec.args.insert(spec.args.end(), args.begin(), args.end());
        spec.cwd = root;
        const ProcessResult result = nift_run_process(spec, true, false);
        if (!result.launched) {
            if (allow_failure) { output.clear(); return true; }
            error = "cannot run git for --affected: " +
                    (result.error.empty() ? "git executable not found" : result.error);
            return false;
        }
        if (result.exit_code != 0) {
            if (allow_failure) { output.clear(); return true; }
            error = "Git " + args.front() + " failed for --affected: " +
                    trim_copy(result.err);
            return false;
        }
        output = result.out;
        return true;
    };
    std::string probe;
    if (!run_git({"rev-parse", "--is-inside-work-tree"}, false, probe)) return false;
    if (trim_copy(probe) != "true") {
        error = "--affected requires a Git working tree; use --changed-files outside Git";
        return false;
    }
    const std::string base = options.base.empty() ? "HEAD" : options.base;
    if (!options.head.empty() && options.base.empty()) {
        error = "--head requires an explicit --base revision";
        return false;
    }
    std::vector<std::string> diff_args = {"diff", "--name-status", "-M"};
    if (options.staged) {
        diff_args.push_back("--cached");
        diff_args.push_back(base);
    } else if (options.unstaged) {
        diff_args.push_back(base);
    } else if (!options.head.empty()) {
        diff_args.push_back(base);
        diff_args.push_back(options.head);
    } else {
        diff_args.push_back(base);
    }
    std::string output;
    if (!run_git(diff_args, false, output)) return false;
    std::istringstream in(output);
    std::string line;
    auto add_path = [&](const std::string& raw) {
        std::string normalized;
        if (!normalize_relative_pattern(trim_copy(raw), normalized)) return;
        if (std::find(changed.begin(), changed.end(), normalized) == changed.end())
            changed.push_back(normalized);
    };
    while (std::getline(in, line)) {
        if (line.empty()) continue;
        const std::size_t first_tab = line.find('\t');
        if (first_tab == std::string::npos) continue;
        const std::string status = line.substr(0, first_tab);
        std::size_t cursor = first_tab + 1;
        while (cursor <= line.size()) {
            const std::size_t tab = line.find('\t', cursor);
            const std::string path = line.substr(cursor, tab == std::string::npos
                                                              ? std::string::npos
                                                              : tab - cursor);
            if (!path.empty()) add_path(path);
            if (tab == std::string::npos) break;
            cursor = tab + 1;
        }
        (void)status;
    }
    if (options.head.empty() && !options.staged) {
        std::string untracked;
        if (!run_git({"ls-files", "--others", "--exclude-standard"}, false, untracked)) return false;
        std::istringstream untracked_in(untracked);
        std::string path;
        while (std::getline(untracked_in, path)) {
            if (!trim_copy(path).empty()) add_path(path);
        }
    }
    return true;
}

bool task_matches_changed_file(const TaskDefinition& task, const std::string& changed) {
    if (task.inputs.empty()) {
        if (task.project_path.empty()) return true;
        if (changed == task.project_path) return true;
        return changed.rfind(task.project_path + "/", 0) == 0;
    }
    return input_paths_for_task(task.inputs, changed);
}

bool changed_file_is_workspace_global(const ::Config& config, const std::string& changed) {
    if (changed == ".nift/config.json") return true;
    for (const auto& project : config.workspace_projects) {
        if (!project.metadata_file.empty() && changed == project.metadata_file) return true;
        if (changed == project.path + "/package.json") return true;
    }
    if (changed == "package.json" || changed == "pnpm-workspace.yaml" ||
        changed == "package-lock.json" || changed == "pnpm-lock.yaml" ||
        changed == "yarn.lock" || changed == "bun.lock" || changed == "bun.lockb")
        return true;
    return false;
}

} // namespace nift::tasks
