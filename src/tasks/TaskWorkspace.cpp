#include "Json.h"
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC optimize("Os")
#endif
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
#include <regex>
#include "Sha256.h"
#include <set>
#include <sstream>
#include <unordered_map>
#include <unordered_set>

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
    add_strings("lockfileInputs", task.lockfile_inputs);
    add_strings("capabilities", task.capabilities);
    if (task.priority != 0) d["priority"] = task.priority;
    if (task.retries > 0) d["retries"] = task.retries;
    if (task.retry_delay_ms > 0) d["retryDelayMs"] = task.retry_delay_ms;
    if (task.restart_policy != "on-failure") d["restart"] = task.restart_policy;
    if (task.restart_delay_ms > 0) d["restartDelayMs"] = task.restart_delay_ms;
    add_strings("exclusiveResources", task.exclusive_resources);
    if (task.persistent) d["persistent"] = true;
    if (!task.distributed_allowed) d["distributed"] = false;
    if (task.dependency_mode != "declared") d["dependencyMode"] = task.dependency_mode;
    if (!task.readiness_command.empty()) {
        json::Document readiness = json::Document::make_object();
        readiness["command"] = task.readiness_command;
        readiness["timeoutSeconds"] = task.readiness_timeout_seconds;
        readiness["intervalMs"] = task.readiness_interval_ms;
        d["readiness"] = readiness;
    }
    add_strings("services", task.services);
    if (!task.env_mode.empty()) d["envMode"] = task.env_mode;
    add_strings("envAllow", task.env_allow);
    add_strings("envPassThrough", task.env_pass_through);
    add_strings("secretEnv", task.env_secret);
    if (task.expand_enabled) {
        json::Document expand = json::Document::make_object();
        json::Document items = json::Document::make_array();
        for (const auto& item : task.expand_items) items.push_back(item);
        expand["items"] = items;
        json::Document files = json::Document::make_array();
        for (const auto& item : task.expand_from_files) files.push_back(item);
        expand["fromFiles"] = files;
        if (!task.expand_from_json.empty()) expand["fromJson"] = task.expand_from_json;
        d["expand"] = expand;
    }
    if (task.split_tests_enabled) {
        json::Document split = json::Document::make_object();
        split["framework"] = task.split_tests_framework;
        json::Document patterns = json::Document::make_array();
        for (const auto& item : task.split_tests_patterns) patterns.push_back(item);
        split["patterns"] = patterns;
        json::Document items = json::Document::make_array();
        for (const auto& item : task.split_tests_items) items.push_back(item);
        split["items"] = items;
        if (!task.split_tests_command.empty()) split["command"] = task.split_tests_command;
        json::Document inputs = json::Document::make_array();
        for (const auto& item : task.split_tests_inputs) inputs.push_back(item);
        split["inputs"] = inputs;
        json::Document outputs = json::Document::make_array();
        for (const auto& item : task.split_tests_outputs) outputs.push_back(item);
        split["outputs"] = outputs;
        d["splitTests"] = split;
    }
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
        "exclusive", "persistent", "readiness", "services", "envMode", "envAllow",
        "envPassThrough", "secretEnv", "expand", "distributed", "splitTests",
        "dependencyMode", "lockfileInputs", "priority", "capabilities",
        "retries", "retryDelayMs", "restart", "restartDelayMs"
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
    std::vector<std::string> tags;
    std::string visibility = "public";
    std::vector<std::string> allowed_dependency_tags;
    std::vector<std::string> forbidden_dependency_tags;
    std::string adapter;
    std::string manifest_name;
    std::string module_path;
    std::vector<std::string> raw_dep_names;
    std::vector<std::string> raw_dep_paths;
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
    static const std::set<std::string> allowed = {"id", "dependsOn", "tasks", "packageManager",
        "tags", "visibility", "allowedDependencies", "forbiddenDependencies"};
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
    if (d.has("tags")) {
        if (!d["tags"].is_array()) {
            error = "project tags must be an array of strings";
            return false;
        }
        for (const auto& item : d["tags"].array) {
            if (!item.is_string() || item.string.empty() ||
                item.string.find('\0') != std::string::npos) {
                error = "project tags must be non-empty strings";
                return false;
            }
            project.tags.push_back(item.string);
        }
    }
    if (d.has("visibility")) {
        if (!d["visibility"].is_string() ||
            (d["visibility"].string != "public" && d["visibility"].string != "internal")) {
            error = "project visibility must be 'public' or 'internal'";
            return false;
        }
        project.visibility = d["visibility"].string;
    }
    auto read_tag_array = [&](const char* key, std::vector<std::string>& out) -> bool {
        if (!d.has(key)) return true;
        if (!d[key].is_array()) {
            error = std::string("project ") + key + " must be an array of tag patterns";
            return false;
        }
        for (const auto& item : d[key].array) {
            if (!item.is_string() || item.string.empty()) {
                error = std::string("project ") + key + " entries must be non-empty strings";
                return false;
            }
            out.push_back(item.string);
        }
        return true;
    };
    if (!read_tag_array("allowedDependencies", project.allowed_dependency_tags) ||
        !read_tag_array("forbiddenDependencies", project.forbidden_dependency_tags))
        return false;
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

std::string read_text_optional(const fs::path& path) {
    const auto text = filesystem::read_file_checked(path);
    return text ? *text : std::string();
}

std::vector<std::string> parse_quoted_strings(const std::string& text) {
    std::vector<std::string> out;
    char quote = 0;
    std::string current;
    for (std::size_t i = 0; i < text.size(); ++i) {
        const char c = text[i];
        if (quote) {
            if (c == quote) {
                out.push_back(current);
                current.clear();
                quote = 0;
            } else if (c == '\\' && i + 1 < text.size()) {
                current.push_back(text[++i]);
            } else {
                current.push_back(c);
            }
        } else if (c == '"' || c == '\'') {
            quote = c;
        }
    }
    return out;
}

std::string toml_section_text(const std::string& text, const std::string& section) {
    std::istringstream in(text);
    std::string line;
    std::string out;
    bool active = false;
    while (std::getline(in, line)) {
        const std::string trimmed = trim_copy(line);
        if (!trimmed.empty() && trimmed.front() == '[' && trimmed.back() == ']') {
            const std::string name = trim_copy(trimmed.substr(1, trimmed.size() - 2));
            active = (name == section);
            continue;
        }
        if (active) out += line + "\n";
    }
    return out;
}

std::vector<std::string> toml_array_value(const std::string& text, const std::string& section,
                                          const std::string& key) {
    const std::string body = section.empty() ? text : toml_section_text(text, section);
    std::istringstream in(body);
    std::string line;
    std::string collected;
    bool collecting = false;
    while (std::getline(in, line)) {
        if (!collecting) {
            std::string trimmed = trim_copy(line);
            if (trimmed.rfind(key, 0) != 0) continue;
            std::string rest = trim_copy(trimmed.substr(key.size()));
            if (rest.empty() || rest.front() != '=') continue;
            collected = rest.substr(1);
            collecting = true;
        } else {
            collected += " " + line;
        }
        if (collected.find(']') != std::string::npos) break;
    }
    return parse_quoted_strings(collected);
}

std::string toml_string_value(const std::string& text, const std::string& section,
                              const std::string& key) {
    const auto values = toml_array_value(text, section, key + "\x1f");
    (void)values;
    const std::string body = section.empty() ? text : toml_section_text(text, section);
    std::istringstream in(body);
    std::string line;
    while (std::getline(in, line)) {
        const std::string trimmed = trim_copy(line);
        if (trimmed.rfind(key, 0) != 0) continue;
        std::string rest = trim_copy(trimmed.substr(key.size()));
        if (rest.empty() || rest.front() != '=') continue;
        rest = trim_copy(rest.substr(1));
        if (rest.size() >= 2 && rest.front() == '"') {
            const std::size_t end = rest.find('"', 1);
            if (end != std::string::npos) return rest.substr(1, end - 1);
        }
    }
    return {};
}

bool read_adapter_root_patterns(const fs::path& root, const std::string& adapter,
                                std::vector<std::string>& patterns, std::string& error) {
    if (adapter == "js") return read_js_workspace_patterns(root, patterns, error);
    if (adapter == "rust" || adapter == "cargo") {
        const std::string text = read_text_optional(root / "Cargo.toml");
        for (const auto& item : toml_array_value(text, "workspace", "members"))
            patterns.push_back(item);
        return true;
    }
    if (adapter == "python" || adapter == "uv") {
        const std::string text = read_text_optional(root / "pyproject.toml");
        for (const auto& item : toml_array_value(text, "tool.uv.workspace", "members"))
            patterns.push_back(item);
        return true;
    }
    if (adapter == "go") {
        const std::string text = read_text_optional(root / "go.work");
        std::istringstream in(text);
        std::string line;
        bool in_use = false;
        while (std::getline(in, line)) {
            const std::string trimmed = trim_copy(line);
            if (trimmed.rfind("use (", 0) == 0) { in_use = true; continue; }
            if (in_use && trimmed == ")") { in_use = false; continue; }
            if (in_use && !trimmed.empty() && trimmed[0] != '/') {
                std::string item = trimmed;
                if (!item.empty() && item.back() == '/') item.pop_back();
                patterns.push_back(item);
            } else if (trimmed.rfind("use ", 0) == 0 && trimmed.find('(') == std::string::npos) {
                patterns.push_back(trim_copy(trimmed.substr(4)));
            }
        }
        return true;
    }
    if (adapter == "cmake") {
        const std::string text = read_text_optional(root / "CMakeLists.txt");
        std::regex re(R"(add_subdirectory\s*\(\s*\"?([^\s\)\"]+))");
        for (std::sregex_iterator it(text.begin(), text.end(), re), end; it != end; ++it) {
            const std::string item = (*it)[1].str();
            if (item.find('$') == std::string::npos) patterns.push_back(item);
        }
        return true;
    }
    if (adapter == "dotnet") {
        std::error_code ec;
        for (fs::directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec)) {
            if (it->path().extension() != ".sln") continue;
            const std::string text = read_text_optional(it->path());
            std::regex re(R"(Project\([^)]*\)\s*=\s*\"[^\"]*\"\s*,\s*\"([^\"]+))");
            for (std::sregex_iterator ri(text.begin(), text.end(), re), end2; ri != end2; ++ri) {
                fs::path project_path((*ri)[1].str());
                project_path = project_path.parent_path();
                const std::string relative = project_path.lexically_normal().generic_string();
                if (!relative.empty() && relative != ".") patterns.push_back(relative);
            }
        }
        if (patterns.empty()) {
            for (fs::recursive_directory_iterator it(root, fs::directory_options::skip_permission_denied, ec), end;
                 !ec && it != end; it.increment(ec)) {
                const std::string name = it->path().filename().string();
                if (name == ".git" || name == "bin" || name == "obj" || name == "node_modules") {
                    it.disable_recursion_pending();
                    continue;
                }
                if (it->path().extension() == ".csproj") {
                    const std::string relative = it->path().parent_path().lexically_relative(root).generic_string();
                    if (!relative.empty() && relative != ".") patterns.push_back(relative);
                }
            }
        }
        std::sort(patterns.begin(), patterns.end());
        patterns.erase(std::unique(patterns.begin(), patterns.end()), patterns.end());
        return true;
    }
    if (adapter == "maven") {
        const std::string text = read_text_optional(root / "pom.xml");
        std::regex re(R"(<module>\s*([^<]+?)\s*</module>)");
        for (std::sregex_iterator it(text.begin(), text.end(), re), end; it != end; ++it)
            patterns.push_back(trim_copy((*it)[1].str()));
        return true;
    }
    if (adapter == "gradle") {
        std::string text = read_text_optional(root / "settings.gradle");
        if (text.empty()) text = read_text_optional(root / "settings.gradle.kts");
        std::regex re(R"(include\s*\(([^)]*)\))");
        for (std::sregex_iterator it(text.begin(), text.end(), re), end; it != end; ++it) {
            for (const auto& raw : parse_quoted_strings((*it)[1].str())) {
                std::string item = raw;
                while (!item.empty() && item.front() == ':') item.erase(item.begin());
                std::replace(item.begin(), item.end(), ':', '/');
                if (!item.empty()) patterns.push_back(item);
            }
        }
        return true;
    }
    if (adapter == "sbt") {
        const std::string text = read_text_optional(root / "build.sbt");
        std::regex re(R"(in\s*\(\s*file\s*\(\s*\"([^\"]+)\"\s*\)\s*\))");
        for (std::sregex_iterator it(text.begin(), text.end(), re), end; it != end; ++it)
            patterns.push_back((*it)[1].str());
        return true;
    }
    if (adapter == "sphinx" || adapter == "mkdocs" || adapter == "doxygen") {
        const char* marker = adapter == "sphinx" ? "conf.py" :
                             (adapter == "mkdocs" ? "mkdocs.yml" : "Doxyfile");
        std::error_code ec;
        for (fs::recursive_directory_iterator it(root, fs::directory_options::skip_permission_denied, ec), end;
             !ec && it != end; it.increment(ec)) {
            const std::string name = it->path().filename().string();
            if (name == ".git" || name == "node_modules" || name == "public") {
                it.disable_recursion_pending();
                continue;
            }
            if (name != marker) continue;
            const fs::path dir = it->path().parent_path();
            if (fs::exists(dir / marker, ec)) {
                const std::string relative = dir.lexically_relative(root).generic_string();
                if (!relative.empty() && relative != ".") patterns.push_back(relative);
            }
        }
        std::sort(patterns.begin(), patterns.end());
        patterns.erase(std::unique(patterns.begin(), patterns.end()), patterns.end());
        return true;
    }
    return true;
}

bool detect_project_adapter(const fs::path& project_root, const std::string& configured,
                            bool auto_all, std::string& adapter) {
    if (!configured.empty() && configured != "auto" && !auto_all) {
        adapter = configured;
        return true;
    }
    std::error_code ec;
    auto has = [&](const char* name) { return fs::exists(project_root / name, ec); };
    if (has("package.json")) { adapter = "js"; return true; }
    if (has("Cargo.toml")) { adapter = "rust"; return true; }
    if (has("pyproject.toml")) { adapter = "python"; return true; }
    if (has("go.mod")) { adapter = "go"; return true; }
    if (has("CMakeLists.txt")) { adapter = "cmake"; return true; }
    if (has("pom.xml")) { adapter = "maven"; return true; }
    if (has("build.gradle") || has("build.gradle.kts")) { adapter = "gradle"; return true; }
    if (has("build.sbt")) { adapter = "sbt"; return true; }
    if (has("conf.py")) { adapter = "sphinx"; return true; }
    if (has("mkdocs.yml") || has("mkdocs.yaml")) { adapter = "mkdocs"; return true; }
    if (has("Doxyfile")) { adapter = "doxygen"; return true; }
    if (has("Makefile") || has("GNUmakefile") || has("makefile")) { adapter = "make"; return true; }
    if (has("build.ninja")) { adapter = "ninja"; return true; }
    if (fs::exists(project_root / ".nift" / "tracked.json", ec)) { adapter = "nift"; return true; }
    for (fs::directory_iterator it(project_root, ec), end; !ec && it != end; it.increment(ec)) {
        if (it->path().extension() == ".csproj") { adapter = "dotnet"; return true; }
    }
    return false;
}

std::string normalize_python_name(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    for (char& c : value)
        if (c == '_' || c == '.') c = '-';
    const std::size_t bracket = value.find_first_of("[<>=!~ ;");
    if (bracket != std::string::npos) value.resize(bracket);
    return value;
}

void enrich_project_metadata(const fs::path& root, DiscoveredProject& project) {
    const fs::path dir = root / project.path;
    const std::string& adapter = project.adapter;
    if (adapter == "rust") {
        const std::string text = read_text_optional(dir / "Cargo.toml");
        project.package_name = toml_string_value(text, "package", "name");
        project.manifest_name = project.package_name;
        for (const char* section : {"dependencies", "dev-dependencies", "build-dependencies"}) {
            const std::string body = toml_section_text(text, section);
            std::istringstream in(body);
            std::string line;
            while (std::getline(in, line)) {
                const std::string trimmed = trim_copy(line);
                if (trimmed.empty() || trimmed.front() == '#') continue;
                const std::size_t eq = trimmed.find('=');
                if (eq == std::string::npos) continue;
                const std::string name = trim_copy(trimmed.substr(0, eq));
                if (name.empty() || name.find(' ') != std::string::npos) continue;
                const std::string value = trimmed.substr(eq + 1);
                const std::size_t path_key = value.find("path");
                if (path_key != std::string::npos) {
                    std::string rest = value.substr(path_key + 4);
                    const std::size_t quote = rest.find('"');
                    if (quote != std::string::npos) {
                        const std::size_t end = rest.find('"', quote + 1);
                        if (end != std::string::npos) {
                            std::string dep_path = rest.substr(quote + 1, end - quote - 1);
                            if (dep_path.rfind("/", 0) != 0)
                                dep_path = (fs::path(project.path) / dep_path).lexically_normal().generic_string();
                            project.raw_dep_paths.push_back(dep_path);
                            continue;
                        }
                    }
                }
                project.raw_dep_names.push_back(name);
            }
        }
    } else if (adapter == "python") {
        const std::string text = read_text_optional(dir / "pyproject.toml");
        project.package_name = toml_string_value(text, "project", "name");
        project.manifest_name = project.package_name;
        for (const auto& dep : toml_array_value(text, "project", "dependencies"))
            project.raw_dep_names.push_back(normalize_python_name(dep));
    } else if (adapter == "go") {
        const std::string text = read_text_optional(dir / "go.mod");
        std::istringstream in(text);
        std::string line;
        bool in_require = false;
        while (std::getline(in, line)) {
            const std::string trimmed = trim_copy(line);
            if (trimmed.rfind("module ", 0) == 0) {
                project.module_path = trim_copy(trimmed.substr(7));
                project.manifest_name = project.module_path;
            } else if (trimmed.rfind("require (", 0) == 0) { in_require = true; }
            else if (in_require && trimmed == ")") { in_require = false; }
            else if (in_require && !trimmed.empty()) {
                std::istringstream parts(trimmed);
                std::string name; parts >> name; if (!name.empty()) project.raw_dep_names.push_back(name);
            } else if (trimmed.rfind("require ", 0) == 0) {
                std::istringstream parts(trimmed.substr(8));
                std::string name; parts >> name; if (!name.empty()) project.raw_dep_names.push_back(name);
            } else if (trimmed.rfind("replace ", 0) == 0) {
                // old => new; record both names for internal module resolution
                const std::size_t arrow = trimmed.find("=>");
                if (arrow != std::string::npos) {
                    std::istringstream parts(trimmed.substr(8, arrow - 8));
                    std::string name; parts >> name; if (!name.empty()) project.raw_dep_names.push_back(name);
                }
            }
        }
        std::error_code ec;
        std::regex import_re(R"(\"([A-Za-z0-9_./-]+)\"|`([A-Za-z0-9_./-]+)`)");
        for (fs::recursive_directory_iterator it(dir, fs::directory_options::skip_permission_denied, ec), end;
             !ec && it != end; it.increment(ec)) {
            if (it->path().extension() != ".go") continue;
            const std::string source = read_text_optional(it->path());
            for (std::sregex_iterator ri(source.begin(), source.end(), import_re), end2; ri != end2; ++ri) {
                const std::string name = (*ri)[1].matched ? (*ri)[1].str() : (*ri)[2].str();
                if (name.find('/') != std::string::npos || name.find('.') != std::string::npos)
                    project.raw_dep_names.push_back(name);
            }
        }
    } else if (adapter == "cmake") {
        const std::string text = read_text_optional(dir / "CMakeLists.txt");
        std::regex project_re(R"(project\s*\(\s*([A-Za-z0-9_.-]+))");
        std::smatch match;
        if (std::regex_search(text, match, project_re)) {
            project.manifest_name = match[1].str();
            project.package_name = project.manifest_name;
        }
        std::regex link_re(R"(target_link_libraries\s*\(([^)]*)\))");
        for (std::sregex_iterator it(text.begin(), text.end(), link_re), end; it != end; ++it) {
            std::istringstream tokens((*it)[1].str());
            std::string token;
            while (tokens >> token) {
                if (token == "PRIVATE" || token == "PUBLIC" || token == "INTERFACE" ||
                    token.find('$') != std::string::npos || token.find(':') != std::string::npos)
                    continue;
                project.raw_dep_names.push_back(token);
            }
        }
    } else if (adapter == "dotnet") {
        std::error_code ec;
        for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
            if (it->path().extension() != ".csproj") continue;
            const std::string text = read_text_optional(it->path());
            project.manifest_name = it->path().stem().string();
            project.package_name = project.manifest_name;
            std::regex ref_re(R"(<ProjectReference[^>]*Include\s*=\s*\"([^\"]+)\"[^>]*>)");
            for (std::sregex_iterator ri(text.begin(), text.end(), ref_re), end2; ri != end2; ++ri) {
                fs::path ref((*ri)[1].str());
                ref = (it->path().parent_path() / ref).lexically_normal();
                const std::string relative = ref.lexically_relative(root).generic_string();
                project.raw_dep_paths.push_back(fs::path(relative).parent_path().generic_string());
            }
            std::regex pkg_re(R"(<PackageReference[^>]*Include\s*=\s*\"([^\"]+)\")");
            for (std::sregex_iterator ri(text.begin(), text.end(), pkg_re), end2; ri != end2; ++ri)
                project.raw_dep_names.push_back((*ri)[1].str());
            break;
        }
    } else if (adapter == "maven") {
        const std::string text = read_text_optional(dir / "pom.xml");
        std::regex id_re(R"(<artifactId>\s*([^<]+?)\s*</artifactId>)");
        bool first = true;
        for (std::sregex_iterator it(text.begin(), text.end(), id_re), end; it != end; ++it) {
            const std::string value = trim_copy((*it)[1].str());
            if (first) { project.manifest_name = value; project.package_name = value; first = false; }
            else project.raw_dep_names.push_back(value);
        }
    } else if (adapter == "gradle") {
        std::string text = read_text_optional(dir / "build.gradle");
        if (text.empty()) text = read_text_optional(dir / "build.gradle.kts");
        project.manifest_name = fs::path(project.path).filename().string();
        std::regex project_re(R"(project\s*\(\s*['\"]:([^'\"]+))");
        for (std::sregex_iterator it(text.begin(), text.end(), project_re), end; it != end; ++it) {
            std::string name = (*it)[1].str();
            std::replace(name.begin(), name.end(), ':', '/');
            project.raw_dep_names.push_back(name);
        }
    } else if (adapter == "sbt") {
        const std::string text = read_text_optional(dir / "build.sbt");
        project.manifest_name = fs::path(project.path).filename().string();
        std::regex dep_re(R"(\.dependsOn\s*\(([^)]*)\))");
        for (std::sregex_iterator it(text.begin(), text.end(), dep_re), end; it != end; ++it) {
            for (const auto& name : parse_quoted_strings((*it)[1].str()))
                project.raw_dep_names.push_back(name);
        }
    }
}

void add_default_adapter_tasks(const std::string& adapter, const fs::path& root,
                               const DiscoveredProject& project,
                               std::map<std::string, TaskDefinition>& tasks) {
    if (!tasks.empty()) return;
    auto add = [&](const std::string& name, const std::string& command,
                   std::vector<std::string> inputs, std::vector<std::string> outputs,
                   std::vector<std::string> deps = {}) {
        if (tasks.count(name)) return;
        TaskDefinition task;
        task.name = name;
        task.command = command;
        task.inputs = std::move(inputs);
        task.outputs = std::move(outputs);
        task.depends_on = std::move(deps);
        task.cache = true;
        task.description = adapter + " default task";
        tasks[name] = std::move(task);
    };
    if (adapter == "rust") {
        add("check", "cargo check", {"src/**", "Cargo.toml", "Cargo.lock"}, {});
        add("build", "cargo build", {"src/**", "Cargo.toml", "Cargo.lock"}, {"target/debug/**"});
        add("test", "cargo test", {"src/**", "tests/**", "Cargo.toml", "Cargo.lock"}, {}, {"build"});
        add("lint", "cargo clippy --all-targets", {"src/**", "tests/**", "Cargo.toml"}, {}, {"build"});
        add("fmt", "cargo fmt --check", {"src/**", "tests/**", "Cargo.toml"}, {});
        add("docs", "cargo doc --no-deps", {"src/**", "Cargo.toml"}, {"target/doc/**"});
    } else if (adapter == "python") {
        const bool uv = fs::exists(root / project.path / "uv.lock");
        add("build", "python3 -m build", {"src/**", "pyproject.toml", "uv.lock"}, {"dist/**"});
        add("test", uv ? "uv run pytest" : "pytest",
            {"src/**", "tests/**", "pyproject.toml", "uv.lock"}, {}, {"build"});
        if (fs::exists(root / project.path / "ruff.toml") ||
            fs::exists(root / project.path / ".ruff.toml"))
            add("lint", "ruff check .", {"src/**", "tests/**", "pyproject.toml", "ruff.toml"}, {});
        if (fs::exists(root / project.path / "conf.py"))
            add("docs", "sphinx-build -b html . _build/html", {"**/*.rst", "**/*.md", "conf.py"},
                {"_build/**"});
        if (fs::exists(root / project.path / "mkdocs.yml"))
            add("docs", "mkdocs build", {"docs/**", "mkdocs.yml"}, {"site/**"});
    } else if (adapter == "go") {
        add("build", "go build ./...", {"**/*.go", "go.mod", "go.sum"}, {});
        add("test", "go test ./...", {"**/*.go", "go.mod", "go.sum"}, {}, {"build"});
        add("lint", "go vet ./...", {"**/*.go", "go.mod", "go.sum"}, {});
    } else if (adapter == "cmake") {
        add("build", "cmake -S . -B build && cmake --build build",
            {"src/**", "include/**", "CMakeLists.txt"}, {"build/**"});
        add("test", "ctest --test-dir build --output-on-failure",
            {"CMakeLists.txt", "tests/**"}, {}, {"build"});
    } else if (adapter == "dotnet") {
        add("build", "dotnet build", {"**/*.cs", "**/*.csproj", "*.sln"}, {"bin/**", "obj/**"});
        add("test", "dotnet test", {"**/*.cs", "**/*.csproj"}, {}, {"build"});
        add("fmt", "dotnet format --verify-no-changes", {"**/*.cs", "**/*.csproj"}, {});
    } else if (adapter == "maven") {
        add("build", "mvn -q package", {"src/**", "pom.xml"}, {"target/**"});
        add("test", "mvn -q test", {"src/**", "pom.xml"}, {}, {"build"});
        add("docs", "mvn -q javadoc:javadoc", {"src/**", "pom.xml"}, {"target/site/**"});
    } else if (adapter == "gradle") {
        const std::string wrapper = fs::exists(root / project.path / "gradlew") ? "./gradlew" : "gradle";
        add("build", wrapper + " build", {"src/**", "build.gradle", "build.gradle.kts", "settings.gradle"},
            {"build/**"});
        add("test", wrapper + " test", {"src/**", "build.gradle", "build.gradle.kts"}, {}, {"build"});
        add("docs", wrapper + " javadoc", {"src/**", "build.gradle", "build.gradle.kts"},
            {"build/docs/**"});
    } else if (adapter == "sbt") {
        add("build", "sbt compile", {"src/**", "build.sbt", "project/**"}, {"target/**"});
        add("test", "sbt test", {"src/**", "build.sbt", "project/**"}, {}, {"build"});
        add("fmt", "sbt scalafmtCheckAll", {"src/**", "build.sbt"}, {});
    } else if (adapter == "sphinx") {
        add("build", "sphinx-build -b html . _build/html", {"**/*.rst", "**/*.md", "conf.py"},
            {"_build/**"});
    } else if (adapter == "mkdocs") {
        add("build", "mkdocs build", {"docs/**", "mkdocs.yml"}, {"site/**"});
    } else if (adapter == "doxygen") {
        add("build", "doxygen Doxyfile", {"**", "!html/**", "!xml/**"}, {"html/**", "xml/**"});
    } else if (adapter == "make") {
        const fs::path dir = root / project.path;
        const fs::path makefile = fs::exists(dir / "Makefile") ? dir / "Makefile" :
                                  (fs::exists(dir / "GNUmakefile") ? dir / "GNUmakefile" :
                                   dir / "makefile");
        const auto text = read_text_optional(makefile);
        std::regex target_re(R"(^([A-Za-z0-9_.-]+)\s*:(?!=))");
        std::set<std::string> targets;
        std::istringstream in(text);
        std::string line;
        while (std::getline(in, line)) {
            if (line.empty() || line[0] == '\t' || line[0] == '#') continue;
            std::smatch match;
            if (std::regex_search(line, match, target_re)) {
                const std::string target = match[1].str();
                if (target != ".PHONY" && target.rfind(".", 0) != 0)
                    targets.insert(target);
            }
        }
        for (const auto& target : targets) {
            if (target.find('%') != std::string::npos) continue;
            if (target == "clean" || target == "distclean") continue;
            add(target, "make " + target, {"Makefile", "GNUmakefile", "makefile", "src/**"}, {});
        }
    } else if (adapter == "ninja") {
        const auto text = read_text_optional(root / project.path / "build.ninja");
        std::regex target_re(R"(^build\s+([^:\s]+)\s*:)");
        std::istringstream in(text);
        std::string line;
        std::set<std::string> targets;
        while (std::getline(in, line)) {
            std::smatch match;
            if (std::regex_search(line, match, target_re)) targets.insert(match[1].str());
        }
        for (const auto& target : targets) {
            if (target.rfind(".", 0) == 0 || target.find('$') != std::string::npos) continue;
            add(target, "ninja " + target, {"build.ninja"}, {});
        }
    } else if (adapter == "nift") {
        add("build", "nift build --all",
            {"content/**", "templates/**", ".nift/tracked.json", ".nift/config.json"},
            {"public/**"});
        tasks["build"].cache = false;
    }
}

bool tag_pattern_matches(const std::string& pattern, const std::string& tag) {
    return match_relative_pattern(pattern, tag);
}

} // namespace

struct CustomAdapterDefinition {
    std::string name;
    std::vector<std::string> detect_files;
    std::vector<std::string> root_patterns;
    std::string manifest;
    std::string name_field = "name";
    std::string dependencies_field = "dependencies";
    std::map<std::string, TaskDefinition> tasks;
};

bool parse_custom_adapter_document(const json::Document& document,
                                   const fs::path& label,
                                   std::map<std::string, CustomAdapterDefinition>& adapters,
                                   std::string& error) {
    if (!document.is_object()) {
        error = "invalid custom adapter '" + label.generic_string() + "': expected a JSON object";
        return false;
    }
    static const std::set<std::string> allowed = {
        "schema", "name", "version", "detect", "rootPatterns", "manifest",
        "nameField", "dependenciesField", "tasks"
    };
    for (const auto& entry : document.object)
        if (!allowed.count(entry.first)) {
            error = "custom adapter '" + label.generic_string() + "' has unknown key '" +
                    entry.first + "'";
            return false;
        }
    if (!document.has("schema") || !document["schema"].is_string() ||
        document["schema"].string != "nift-adapter-v1") {
        error = "custom adapter '" + label.generic_string() + "' must declare schema nift-adapter-v1";
        return false;
    }
    if (!document.has("name") || !document["name"].is_string() ||
        document["name"].string.empty()) {
        error = "custom adapter '" + label.generic_string() + "' must declare a name";
        return false;
    }
    CustomAdapterDefinition adapter;
    adapter.name = document["name"].string;
    if (adapter.name == "." || adapter.name == ".." ||
        adapter.name.find("..") != std::string::npos) {
        error = "custom adapter has an invalid name";
        return false;
    }
    for (unsigned char c : adapter.name)
        if (!(std::isalnum(c) || c == '-' || c == '_' || c == '.')) {
            error = "custom adapter has an invalid name";
            return false;
        }
    if (document.has("detect")) {
        if (!document["detect"].is_array()) {
            error = "custom adapter detect must be an array of filenames";
            return false;
        }
        for (const auto& item : document["detect"].array) {
            if (!item.is_string() || item.string.empty() ||
                item.string.find("..") != std::string::npos ||
                item.string.find('\\') != std::string::npos ||
                item.string.find('/') != std::string::npos ||
                item.string.front() == '/' || item.string.find(':') != std::string::npos) {
                error = "custom adapter detect entries must be simple filenames";
                return false;
            }
            adapter.detect_files.push_back(item.string);
        }
    }
    if (document.has("rootPatterns")) {
        if (!document["rootPatterns"].is_array()) {
            error = "custom adapter rootPatterns must be an array";
            return false;
        }
        for (const auto& item : document["rootPatterns"].array) {
            if (!item.is_string() || item.string.empty()) {
                error = "custom adapter rootPatterns entries must be non-empty strings";
                return false;
            }
            std::string normalized_pattern;
            if (!normalize_relative_pattern(item.string, normalized_pattern)) {
                error = "custom adapter rootPatterns entries must be relative paths";
                return false;
            }
            adapter.root_patterns.push_back(normalized_pattern);
        }
    }
    auto read_optional = [&](const char* key, std::string& target) -> bool {
        if (!document.has(key)) return true;
        if (!document[key].is_string() || document[key].string.empty()) {
            error = std::string("custom adapter ") + key + " must be a non-empty string";
            return false;
        }
        target = document[key].string;
        return true;
    };
    if (!read_optional("manifest", adapter.manifest) ||
        !read_optional("nameField", adapter.name_field) ||
        !read_optional("dependenciesField", adapter.dependencies_field)) return false;
    if (document.has("tasks")) {
        if (!document["tasks"].is_object() ||
            !parse_task_table(document["tasks"], adapter.tasks, error)) return false;
    }
    if (adapters.count(adapter.name)) {
        error = "duplicate custom adapter name '" + adapter.name + "'";
        return false;
    }
    adapters[adapter.name] = std::move(adapter);
    return true;
}

bool run_custom_adapter_script(const fs::path& root, const fs::path& script,
                               std::string& output, std::string& error) {
    ProcessSpec spec;
    const std::string extension = script.extension().string();
    if (extension == ".sh") {
        std::string shell;
        if (!nift_find_executable("sh", shell)) shell = "/bin/sh";
        spec.program = shell;
        spec.args = {script.string(), "describe"};
    } else if (extension == ".py") {
        std::string python;
        if (!nift_find_executable("python3", python)) python = "python3";
        spec.program = python;
        spec.args = {script.string(), "describe"};
    } else {
#ifdef _WIN32
        if (extension == ".cmd" || extension == ".bat") {
            spec.program = "cmd.exe";
            spec.raw_command_line = "cmd.exe /D /S /C \"" + script.string() + " describe\"";
        } else {
            spec.program = script.string();
            spec.args = {"describe"};
        }
#else
        spec.program = script.string();
        spec.args = {"describe"};
#endif
    }
    spec.cwd = root;
    spec.env["NIFT_ADAPTER_DESCRIBE"] = "1";
    const ProcessResult result = nift_run_process(spec, true, false, 1024 * 1024);
    if (!result.launched) {
        error = "adapter script '" + script.generic_string() + "' could not be launched" +
                (result.error.empty() ? "" : ": " + result.error);
        return false;
    }
    if (result.exit_code != 0) {
        error = "adapter script '" + script.generic_string() + "' exited with status " +
                std::to_string(result.exit_code);
        return false;
    }
    output = result.out;
    return true;
}

bool load_custom_adapters(const fs::path& root,
                          std::map<std::string, CustomAdapterDefinition>& adapters,
                          std::string& error) {
    adapters.clear();
    const fs::path dir = root / ".nift" / "adapters";
    std::error_code ec;
    if (!fs::is_directory(dir, ec)) return true;
    std::vector<fs::path> files;
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        if (!fs::is_regular_file(it->path(), ec)) continue;
        const std::string ext = it->path().extension().string();
        if (ext == ".json" || ext == ".sh" || ext == ".py" || ext == ".cmd" ||
            ext == ".bat" || ext == ".js" || ext == ".rb" || ext == ".pl")
            files.push_back(it->path());
    }
    std::sort(files.begin(), files.end());
    const fs::path cache_path = root / ".nift" / "tasks" / "adapters-cache.json";
    json::Document cache;
    bool cache_loaded = false;
    {
        std::string cache_error;
        if (load_json_file(cache_path, cache, cache_error) && cache.is_object() &&
            cache.has("scripts") && cache["scripts"].is_object()) cache_loaded = true;
        else cache = json::Document::make_object();
    }
    if (!cache.has("scripts") || !cache["scripts"].is_object())
        cache["scripts"] = json::Document::make_object();
    cache["schema"] = "nift-adapter-cache-v1";
    bool cache_dirty = false;
    for (const auto& file : files) {
        json::Document document;
        if (file.extension() != ".json") {
            const auto bytes = filesystem::read_file_checked(file);
            if (!bytes) {
                error = "cannot read adapter script '" + file.generic_string() + "'";
                return false;
            }
            const std::string signature = std::to_string(filesystem::hash_bytes(*bytes)) + ":" +
                                          std::to_string(bytes->size());
            const std::string rel = file.lexically_relative(root).generic_string();
            std::string script_output;
            bool cached_hit = false;
            if (cache_loaded && cache["scripts"].has(rel) && cache["scripts"][rel].is_object() &&
                cache["scripts"][rel].has("signature") && cache["scripts"][rel]["signature"].is_string() &&
                cache["scripts"][rel]["signature"].string == signature &&
                cache["scripts"][rel].has("output") && cache["scripts"][rel]["output"].is_string()) {
                script_output = cache["scripts"][rel]["output"].string;
                cached_hit = true;
            }
            if (!cached_hit) {
                if (!run_custom_adapter_script(root, file, script_output, error)) return false;
                json::Document entry = json::Document::make_object();
                entry["signature"] = signature;
                entry["output"] = script_output;
                cache["scripts"][rel] = entry;
                cache_dirty = true;
            }
            std::string parse_error;
            if (!nift_json::parse(script_output, document, parse_error)) {
                error = "adapter script '" + file.generic_string() +
                        "' produced invalid JSON: " + parse_error;
                return false;
            }
        } else {
            std::string parse_error;
            if (!load_json_file(file, document, parse_error)) {
                error = "invalid custom adapter '" + file.generic_string() + "'" +
                        (parse_error.empty() ? "" : ": " + parse_error);
                return false;
            }
        }
        if (!parse_custom_adapter_document(document, file, adapters, error)) return false;
    }
    if (cache_dirty) {
        std::error_code dir_ec;
        fs::create_directories(cache_path.parent_path(), dir_ec);
        if (!dir_ec) {
            std::string ignored;
            (void)save_json_file(cache_path, cache);
        }
    }
    return true;
}

bool enrich_custom_project(const fs::path& root, const CustomAdapterDefinition& adapter,
                           DiscoveredProject& project) {
    if (adapter.manifest.empty()) return false;
    const fs::path manifest_path = root / project.path / adapter.manifest;
    json::Document document;
    std::string error;
    if (!load_json_file(manifest_path, document, error) || !document.is_object()) return false;
    if (document.has(adapter.name_field) && document[adapter.name_field].is_string()) {
        project.package_name = document[adapter.name_field].string;
        project.manifest_name = project.package_name;
    }
    if (document.has(adapter.dependencies_field) &&
        document[adapter.dependencies_field].is_object()) {
        for (const auto& dep : document[adapter.dependencies_field].object)
            project.raw_dep_names.push_back(dep.first);
    }
    return true;
}

bool check_source_level_boundaries(const fs::path& root, const ::Config& config,
                                   const std::vector<DiscoveredProject>& projects,
                                   std::string& error) {
    if (!config.workspace.source_boundaries) return true;
    auto extension_in = [](const std::string& ext, std::initializer_list<const char*> list) {
        for (const char* item : list) if (ext == item) return true;
        return false;
    };
    // Indexed project resolution: avoid scanning every project for every import.
    std::unordered_map<std::string, std::vector<const DiscoveredProject*>> js_packages;
    std::unordered_map<std::string, std::vector<const DiscoveredProject*>> python_names;
    std::unordered_map<std::string, std::vector<const DiscoveredProject*>> rust_crates;
    std::unordered_map<std::string, std::vector<const DiscoveredProject*>> go_modules;
    std::unordered_map<std::string, const DiscoveredProject*> project_paths;
    std::unordered_map<std::string, std::unordered_set<std::string>> project_dep_sets;
    for (const auto& other : projects) {
        if (!other.package_name.empty()) {
            js_packages[other.package_name].push_back(&other);
            python_names[normalize_python_name(other.package_name)].push_back(&other);
            std::string crate = other.package_name;
            std::replace(crate.begin(), crate.end(), '-', '_');
            rust_crates[crate].push_back(&other);
        }
        python_names[normalize_python_name(other.id)].push_back(&other);
        if (!other.module_path.empty()) go_modules[other.module_path].push_back(&other);
        project_paths[other.path] = &other;
        project_dep_sets[other.id] = std::unordered_set<std::string>(
            other.dependency_ids.begin(), other.dependency_ids.end());
    }
    auto unique_lookup = [&](const std::unordered_map<std::string,
                             std::vector<const DiscoveredProject*>>& index,
                             const std::string& key,
                             const std::string& source_id) -> const DiscoveredProject* {
        const auto found = index.find(key);
        if (found == index.end()) return nullptr;
        const DiscoveredProject* result = nullptr;
        for (const auto* candidate : found->second) {
            if (candidate->id == source_id) continue;
            if (result != nullptr && result->id != candidate->id) return nullptr;
            result = candidate;
        }
        return result;
    };
    auto lookup_js_package = [&](const std::string& spec, const std::string& source_id) -> const DiscoveredProject* {
        bool ambiguous = false;
        const DiscoveredProject* result = nullptr;
        auto consider = [&](const std::string& key) {
            if (ambiguous) return;
            const auto found = js_packages.find(key);
            if (found == js_packages.end()) return;
            for (const auto* candidate : found->second) {
                if (candidate->id == source_id) continue;
                if (result != nullptr && result->id != candidate->id) { ambiguous = true; return; }
                result = candidate;
            }
        };
        consider(spec);
        for (std::size_t position = spec.find('/'); position != std::string::npos;
             position = spec.find('/', position + 1)) {
            consider(spec.substr(0, position));
        }
        return ambiguous ? nullptr : result;
    };
    auto lookup_go_module = [&](const std::string& spec, const std::string& source_id) -> const DiscoveredProject* {
        bool ambiguous = false;
        const DiscoveredProject* result = nullptr;
        auto consider = [&](const std::string& key) {
            if (ambiguous) return;
            const auto found = go_modules.find(key);
            if (found == go_modules.end()) return;
            for (const auto* candidate : found->second) {
                if (candidate->id == source_id) continue;
                if (result != nullptr && result->id != candidate->id) { ambiguous = true; return; }
                result = candidate;
            }
        };
        consider(spec);
        std::size_t position = spec.rfind('/');
        while (position != std::string::npos) {
            consider(spec.substr(0, position));
            if (position == 0) break;
            position = spec.rfind('/', position - 1);
        }
        return ambiguous ? nullptr : result;
    };
    auto lookup_relative_path = [&](const std::string& rel, const std::string& source_id) -> const DiscoveredProject* {
        const DiscoveredProject* result = nullptr;
        std::string prefix = rel;
        while (!prefix.empty()) {
            const auto found = project_paths.find(prefix);
            if (found != project_paths.end() && found->second->id != source_id) {
                if (result != nullptr && result->id != found->second->id) return nullptr;
                result = found->second;
            }
            const std::size_t slash = prefix.rfind('/');
            if (slash == std::string::npos) break;
            prefix.resize(slash);
        }
        return result;
    };
    std::unordered_map<std::string, std::string> import_resolution_cache;
    for (const auto& project : projects) {
        const fs::path project_dir = root / project.path;
        std::error_code ec;
        if (!fs::is_directory(project_dir, ec)) continue;
        fs::recursive_directory_iterator it(project_dir, fs::directory_options::skip_permission_denied, ec), end;
        for (; !ec && it != end; it.increment(ec)) {
            const auto status = it->symlink_status(ec);
            if (fs::is_directory(status) && !fs::is_symlink(status)) {
                const std::string name = it->path().filename().string();
                if (name == ".git" || name == ".nift" || name == "node_modules" || name == "target" ||
                    name == "dist" || name == "build" || name == "public" || name == "__pycache__") {
                    it.disable_recursion_pending();
                    continue;
                }
            }
            if (!fs::is_regular_file(status)) continue;
            const std::string ext = it->path().extension().string();
            std::vector<std::string> specifiers;
            if (extension_in(ext, {".js", ".jsx", ".ts", ".tsx", ".mjs", ".cjs", ".vue", ".svelte"})) {
                const auto text = filesystem::read_file_checked(it->path());
                if (!text) continue;
                static const std::regex import_re(R"((?:from\s+|import\s*\(\s*|require\s*\(\s*|import\s+)["']([^"']+)["'])");
                for (std::sregex_iterator ri(text->begin(), text->end(), import_re), end2; ri != end2; ++ri)
                    specifiers.push_back((*ri)[1].str());
            } else if (ext == ".py") {
                const auto text = filesystem::read_file_checked(it->path());
                if (!text) continue;
                std::istringstream in(*text);
                std::string line;
                std::regex from_re(R"(^\s*from\s+([A-Za-z0-9_.]+)\s+import\b)");
                std::regex import_re(R"(^\s*import\s+([A-Za-z0-9_., ]+))");
                while (std::getline(in, line)) {
                    std::smatch match;
                    if (std::regex_search(line, match, from_re)) {
                        specifiers.push_back(match[1].str());
                    } else if (std::regex_search(line, match, import_re)) {
                        std::istringstream names(match[1].str());
                        std::string item;
                        while (std::getline(names, item, ',')) {
                            const std::size_t space = item.find_first_of(" \t");
                            if (space != std::string::npos) item.resize(space);
                            if (!item.empty()) specifiers.push_back(item);
                        }
                    }
                }
            } else if (ext == ".rs") {
                const auto text = filesystem::read_file_checked(it->path());
                if (!text) continue;
                std::istringstream in(*text);
                std::string line;
                std::regex use_re(R"(\b(?:use|extern\s+crate)\s+([A-Za-z_][A-Za-z0-9_]*))");
                while (std::getline(in, line)) {
                    std::smatch match;
                    if (std::regex_search(line, match, use_re)) specifiers.push_back(match[1].str());
                }
            } else if (ext == ".go") {
                const auto text = filesystem::read_file_checked(it->path());
                if (!text) continue;
                std::istringstream in(*text);
                std::string line;
                bool in_import = false;
                std::regex quoted_re(R"re("([^"]+)")re");
                std::regex single_re(R"re(^import\s+"([^"]+)")re");
                while (std::getline(in, line)) {
                    const std::string trimmed = line;
                    if (trimmed.find("import (") != std::string::npos) { in_import = true; continue; }
                    if (in_import && trimmed.find(')') != std::string::npos) { in_import = false; continue; }
                    std::smatch match;
                    if (!in_import && std::regex_search(trimmed, match, single_re)) {
                        specifiers.push_back(match[1].str());
                    } else if (in_import) {
                        for (std::sregex_iterator ri(trimmed.begin(), trimmed.end(), quoted_re), end2; ri != end2; ++ri)
                            specifiers.push_back((*ri)[1].str());
                    }
                }
            } else {
                continue;
            }
            for (const auto& raw_spec : specifiers) {
                if (raw_spec.empty()) continue;
                std::string spec = raw_spec;
                if (spec.rfind("node:", 0) == 0 || spec.rfind("std::", 0) == 0 ||
                    spec.rfind("core::", 0) == 0 || spec.rfind("crate::", 0) == 0 ||
                    spec.rfind("super::", 0) == 0 || spec.rfind("self::", 0) == 0)
                    continue;
                const bool js_file = ext == ".js" || ext == ".jsx" || ext == ".ts" ||
                    ext == ".tsx" || ext == ".mjs" || ext == ".cjs" ||
                    ext == ".vue" || ext == ".svelte";
                const bool js_semantics = project.adapter == "js" || js_file;
                if (js_semantics && !spec.empty() && spec.front() == '.') {
                    std::error_code path_ec;
                    const fs::path resolved = fs::weakly_canonical(
                        (it->path().parent_path() / spec).lexically_normal(), path_ec);
                    if (!path_ec) {
                        const std::string rel = resolved.lexically_relative(root).generic_string();
                        const DiscoveredProject* target = lookup_relative_path(rel, project.id);
                        if (target != nullptr && !project_dep_sets[project.id].count(target->id)) {
                            error = "source boundary violation: project '" + project.id +
                                    "' imports project '" + target->id + "' (" + raw_spec + " in " +
                                    it->path().lexically_relative(root).generic_string() +
                                    ") without declaring it in project dependencies";
                            return false;
                        }
                    }
                    continue;
                }
                std::string cache_key = project.id + "\x1f" + ext + "\x1f" + spec;
                std::string target_id;
                const auto cached = import_resolution_cache.find(cache_key);
                if (cached != import_resolution_cache.end()) {
                    target_id = cached->second;
                } else {
                    const DiscoveredProject* target = nullptr;
                    if (js_semantics) {
                        target = lookup_js_package(spec, project.id);
                    } else if (ext == ".py") {
                        const std::string top = spec.substr(0, spec.find('.'));
                        target = unique_lookup(python_names, normalize_python_name(top), project.id);
                    } else if (ext == ".rs") {
                        target = unique_lookup(rust_crates, spec, project.id);
                    } else if (ext == ".go") {
                        target = lookup_go_module(spec, project.id);
                    }
                    target_id = target != nullptr ? target->id : "";
                    import_resolution_cache[cache_key] = target_id;
                }
                if (target_id.empty()) continue;
                if (!project_dep_sets[project.id].count(target_id)) {
                    error = "source boundary violation: project '" + project.id + "' imports project '" +
                            target_id + "' (" + raw_spec + " in " +
                            it->path().lexically_relative(root).generic_string() +
                            ") without declaring it in project dependencies";
                    return false;
                }
            }
        }
        if (ec) {
            error = "cannot scan source dependencies for project '" + project.id + "': " + ec.message();
            return false;
        }
    }
    return true;
}

bool expand_workspace_tasks(const fs::path& root, ::Config& config, std::string& error) {
    config.workspace_projects.clear();
    if (!config.workspace.enabled) return true;
    if (!error.empty()) error.clear();
    std::map<std::string, CustomAdapterDefinition> custom_adapters;
    if (!load_custom_adapters(root, custom_adapters, error)) return false;
    if (!config.workspace.adapter.empty() && config.workspace.adapter != "auto" &&
        !custom_adapters.count(config.workspace.adapter)) {
        static const std::set<std::string> builtin_adapters = {
            "js", "rust", "cargo", "python", "uv", "go", "cmake", "dotnet", "maven",
            "gradle", "sbt", "sphinx", "mkdocs", "doxygen", "make", "ninja", "nift"
        };
        if (!builtin_adapters.count(config.workspace.adapter)) {
            error = "unsupported workspace adapter '" + config.workspace.adapter + "'";
            return false;
        }
    }

    std::vector<std::string> patterns = config.workspace.project_patterns;
    if (patterns.empty() && !config.workspace.adapter.empty()) {
        if (config.workspace.adapter == "auto" || config.workspace.auto_adapters) {
            for (const char* candidate : {"js", "rust", "python", "go", "cmake", "dotnet",
                                          "maven", "gradle", "sbt", "sphinx", "mkdocs",
                                          "doxygen", "make", "ninja", "nift"}) {
                std::vector<std::string> found;
                if (!read_adapter_root_patterns(root, candidate, found, error)) return false;
                for (const auto& item : found)
                    if (std::find(patterns.begin(), patterns.end(), item) == patterns.end())
                        patterns.push_back(item);
            }
            for (const auto& entry : custom_adapters)
                for (const auto& item : entry.second.root_patterns)
                    if (std::find(patterns.begin(), patterns.end(), item) == patterns.end())
                        patterns.push_back(item);
        } else if (custom_adapters.count(config.workspace.adapter)) {
            patterns = custom_adapters.at(config.workspace.adapter).root_patterns;
        } else if (!read_adapter_root_patterns(root, config.workspace.adapter, patterns, error)) {
            return false;
        }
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
        bool has_adapter = detect_project_adapter(root / relative, config.workspace.adapter,
                                                  config.workspace.auto_adapters, project.adapter);
        const CustomAdapterDefinition* custom_adapter = nullptr;
        if (!config.workspace.adapter.empty() && custom_adapters.count(config.workspace.adapter)) {
            project.adapter = config.workspace.adapter;
            custom_adapter = &custom_adapters.at(config.workspace.adapter);
        } else if (!has_adapter || config.workspace.adapter == "auto" ||
                   config.workspace.auto_adapters) {
            for (const auto& entry : custom_adapters) {
                for (const auto& detect : entry.second.detect_files) {
                    std::error_code detect_ec;
                    if (fs::exists(root / relative / detect, detect_ec)) {
                        project.adapter = entry.first;
                        custom_adapter = &entry.second;
                        has_adapter = true;
                        break;
                    }
                }
                if (custom_adapter != nullptr) break;
            }
        }
        (void)has_adapter;
        const fs::path package_file = root / relative / "package.json";
        if (project.adapter == "js" && filesystem::path_exists(package_file)) {
            json::Document package;
            std::string package_error;
            if (load_json_file(package_file, package, package_error) && package.is_object()) {
                if (package.has("name") && package["name"].is_string() && !package["name"].string.empty()) {
                    project.package_name = package["name"].string;
                    project.manifest_name = project.package_name;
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
        if (custom_adapter != nullptr) enrich_custom_project(root, *custom_adapter, project);
        else enrich_project_metadata(root, project);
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
    std::unordered_map<std::string, std::vector<const DiscoveredProject*>> by_package_name;
    std::unordered_map<std::string, std::vector<const DiscoveredProject*>> by_python_name;
    std::unordered_map<std::string, std::vector<const DiscoveredProject*>> by_go_module;
    std::unordered_map<std::string, std::vector<const DiscoveredProject*>> by_manifest_name;
    std::unordered_map<std::string, std::vector<const DiscoveredProject*>> by_id;
    std::unordered_map<std::string, std::vector<const DiscoveredProject*>> by_basename;
    std::unordered_map<std::string, std::vector<const DiscoveredProject*>> by_path;
    auto index_add = [](auto& index, const std::string& key, const DiscoveredProject* project) {
        if (!key.empty()) index[key].push_back(project);
    };
    for (const auto& project : projects) {
        index_add(by_package_name, project.package_name, &project);
        if (!project.package_name.empty())
            index_add(by_python_name, normalize_python_name(project.package_name), &project);
        index_add(by_go_module, project.module_path, &project);
        index_add(by_manifest_name, project.manifest_name, &project);
        index_add(by_id, project.id, &project);
        index_add(by_basename, fs::path(project.path).filename().string(), &project);
        index_add(by_path, project.path, &project);
    }
    auto project_for_dep_name = [&](const DiscoveredProject& source, const std::string& raw)
        -> const DiscoveredProject* {
        std::vector<const DiscoveredProject*> candidates;
        auto add_from = [&](const auto& index, const std::string& key) {
            const auto found = index.find(key);
            if (found == index.end()) return;
            for (const auto* project : found->second) {
                if (std::find(candidates.begin(), candidates.end(), project) == candidates.end())
                    candidates.push_back(project);
            }
        };
        if (source.adapter == "js") {
            add_from(by_package_name, raw);
        } else if (source.adapter == "python") {
            add_from(by_python_name, normalize_python_name(raw));
        } else if (source.adapter == "go") {
            add_from(by_go_module, raw);
            for (std::size_t position = raw.find('/'); position != std::string::npos;
                 position = raw.find('/', position + 1)) {
                add_from(by_go_module, raw.substr(0, position));
            }
        } else if (source.adapter == "rust") {
            add_from(by_package_name, raw);
            add_from(by_manifest_name, raw);
            add_from(by_id, raw);
        } else if (source.adapter == "cmake" || source.adapter == "maven" ||
                   source.adapter == "dotnet") {
            add_from(by_manifest_name, raw);
            add_from(by_id, raw);
            add_from(by_package_name, raw);
        } else {
            add_from(by_id, raw);
            add_from(by_manifest_name, raw);
            add_from(by_package_name, raw);
            add_from(by_basename, raw);
        }
        const DiscoveredProject* match = nullptr;
        for (const auto* other : candidates) {
            if (other->id == source.id) continue;
            if (match != nullptr && match->id != other->id) return nullptr;
            match = other;
        }
        return match;
    };
    for (auto& project : projects) {
        std::unordered_set<std::string> dependency_set;
        auto add_dependency = [&](const std::string& id) {
            if (id == project.id) return;
            if (dependency_set.insert(id).second) project.dependency_ids.push_back(id);
        };
        if (project.adapter == "js") {
            json::Document package;
            std::string parse_error;
            const fs::path package_path = root / project.path / "package.json";
            if (load_json_file(package_path, package, parse_error) && package.is_object()) {
                for (const char* key : {"dependencies", "devDependencies", "peerDependencies",
                                        "optionalDependencies"}) {
                    if (!package.has(key) || !package[key].is_object()) continue;
                    for (const auto& dep : package[key].object) {
                        const auto found = package_name_to_id.find(dep.first);
                        if (found != package_name_to_id.end()) add_dependency(found->second);
                    }
                }
            }
        }
        for (const auto& raw : project.raw_dep_names) {
            const DiscoveredProject* match = project_for_dep_name(project, raw);
            if (match != nullptr) add_dependency(match->id);
        }
        for (const auto& raw_path : project.raw_dep_paths) {
            std::string normalized = raw_path;
            while (!normalized.empty() && normalized.back() == '/') normalized.pop_back();
            const auto found = by_path.find(normalized);
            if (found == by_path.end()) continue;
            for (const auto* other : found->second) add_dependency(other->id);
        }
        std::sort(project.dependency_ids.begin(), project.dependency_ids.end());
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
    auto project_has_tag = [](const DiscoveredProject& project, const std::string& pattern) {
        for (const auto& tag : project.tags)
            if (tag_pattern_matches(pattern, tag)) return true;
        return false;
    };
    for (const auto& project : projects) {
        for (const auto& dep_id : project.dependency_ids) {
            const auto& target = *project_by_id.at(dep_id);
            if (target.visibility == "internal") {
                error = "project '" + project.id + "' depends on internal project '" + dep_id + "'";
                return false;
            }
            if (!project.forbidden_dependency_tags.empty()) {
                for (const auto& pattern : project.forbidden_dependency_tags) {
                    if (project_has_tag(target, pattern)) {
                        error = "project '" + project.id + "' has a forbidden dependency on '" +
                                dep_id + "' matching tag '" + pattern + "'";
                        return false;
                    }
                }
            }
            if (!project.allowed_dependency_tags.empty()) {
                bool allowed = false;
                for (const auto& pattern : project.allowed_dependency_tags)
                    if (project_has_tag(target, pattern)) { allowed = true; break; }
                if (!allowed) {
                    error = "project '" + project.id + "' depends on '" + dep_id +
                            "' which matches no allowedDependencies tag";
                    return false;
                }
            }
            for (const auto& rule : config.workspace.boundaries) {
                if (!project_has_tag(project, rule.from_tag)) continue;
                for (const auto& pattern : rule.disallow_tags) {
                    if (project_has_tag(target, pattern)) {
                        error = rule.message.empty()
                            ? ("boundary violation: project '" + project.id +
                               "' may not depend on '" + dep_id + "' (tag '" + pattern + "')")
                            : ("boundary violation: " + rule.message);
                        return false;
                    }
                }
                if (!rule.allow_tags.empty()) {
                    bool allowed = false;
                    for (const auto& pattern : rule.allow_tags)
                        if (project_has_tag(target, pattern)) { allowed = true; break; }
                    if (!allowed) {
                        error = rule.message.empty()
                            ? ("boundary violation: project '" + project.id +
                               "' dependency on '" + dep_id + "' is not in the allowed tag set")
                            : ("boundary violation: " + rule.message);
                        return false;
                    }
                }
            }
        }
    }
    if (config.workspace.project_cycle_policy != "allow") {
        std::map<std::string, int> color;
        std::vector<std::string> stack;
        std::function<bool(const std::string&)> visit = [&](const std::string& id) -> bool {
            color[id] = 1;
            stack.push_back(id);
            const auto& project = *project_by_id.at(id);
            for (const auto& dep : project.dependency_ids) {
                if (color[dep] == 0) {
                    if (!visit(dep)) return false;
                } else if (color[dep] == 1) {
                    std::string chain;
                    bool started = false;
                    for (const auto& name : stack) {
                        if (name == dep) started = true;
                        if (!started) continue;
                        if (!chain.empty()) chain += " -> ";
                        chain += name;
                    }
                    if (!chain.empty()) chain += " -> ";
                    chain += dep;
                    error = "project dependency cycle detected: " + chain;
                    return false;
                }
            }
            stack.pop_back();
            color[id] = 2;
            return true;
        };
        for (const auto& project : projects) {
            if (color[project.id] == 0 && !visit(project.id)) return false;
        }
    }

    if (!check_source_level_boundaries(root, config, projects, error)) return false;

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
            if (!task.split_tests_enabled && task.has_command() == task.is_script()) {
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
                    const bool service_like = script.first == "dev" || script.first == "start" ||
                                              script.first == "serve" || script.first == "watch";
                    task.persistent = service_like;
                    task.cache = !service_like;
                    task.description = "package script '" + script.first + "'";
                    tasks[script.first] = std::move(task);
                }
            }
        }
        if (!project.adapter.empty() && project.adapter != "js" && tasks.empty()) {
            const auto custom = custom_adapters.find(project.adapter);
            if (custom != custom_adapters.end()) {
                for (const auto& entry : custom->second.tasks)
                    tasks[entry.first] = entry.second;
            } else {
                add_default_adapter_tasks(project.adapter, root, project, tasks);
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

    std::unordered_map<std::string, std::vector<std::string>> task_name_projects;
    for (const auto& project : projects) {
        for (const auto& entry : effective[project.id].tasks)
            task_name_projects[entry.first].push_back(project.id);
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
            std::unordered_set<std::string> seen;
            for (const auto& dep_project : project.dependency_ids) {
                if (!effective_task_exists(dep_project, suffix)) {
                    err = context + " needs task '" + suffix + "' in project '" + dep_project +
                          "', but it is not defined";
                    return false;
                }
                const std::string resolved = dep_project + ":" + suffix;
                if (seen.insert(resolved).second) out.push_back(resolved);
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
            const auto found = task_name_projects.find(spec);
            const std::size_t matches = found == task_name_projects.end() ? 0 : found->second.size();
            if (matches == 0) {
                err = context + " depends on unknown task '" + spec + "'";
                return false;
            }
            if (matches > 1) {
                err = context + " dependency '" + spec + "' is ambiguous; use project:task";
                return false;
            }
            resolved = found->second.front() + ":" + spec;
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
        record.tags = project.tags;
        record.visibility = project.visibility;
        record.package_name = project.package_name;
        record.dependency_names = project.raw_dep_names;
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
            task.services.clear();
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
            for (const auto& spec : base.services) {
                std::vector<std::string> resolved;
                if (!resolve_dependency(project, spec, entry.first, false, resolved, error))
                    return false;
                task.services.insert(task.services.end(), resolved.begin(), resolved.end());
            }
            if (!base.expand_from_files.empty()) {
                task.expand_from_files = base.expand_from_files;
                transform_patterns(task.expand_from_files, project.path, "expand.fromFiles", error);
                if (!error.empty()) return false;
            }
            if (!base.expand_from_json.empty()) {
                task.expand_from_json = transform_project_path(
                    base.expand_from_json, project.path, "expand.fromJson", error, false);
                if (!error.empty()) return false;
            }
            if (base.split_tests_enabled) {
                if (!task.split_tests_patterns.empty()) {
                    transform_patterns(task.split_tests_patterns, project.path,
                                       "splitTests.patterns", error);
                    if (!error.empty()) return false;
                }
                if (!task.split_tests_inputs.empty()) {
                    transform_patterns(task.split_tests_inputs, project.path,
                                       "splitTests.inputs", error);
                    if (!error.empty()) return false;
                }
                if (!task.split_tests_outputs.empty()) {
                    transform_patterns(task.split_tests_outputs, project.path,
                                       "splitTests.outputs", error);
                    if (!error.empty()) return false;
                }
            }
            {
                static const std::set<std::string> lockfile_names = {
                    "package-lock.json", "pnpm-lock.yaml", "yarn.lock", "bun.lock", "bun.lockb",
                    "Cargo.lock", "uv.lock", "poetry.lock", "Pipfile.lock", "requirements.txt",
                    "go.sum", "packages.lock.json", "gradle.lockfile", "dependencies.lock",
                    "pom.xml"
                };
                std::vector<std::string> remaining_inputs;
                for (const auto& pattern : task.inputs) {
                    bool consumed = false;
                    if (!pattern_is_exclusion(pattern)) {
                        const std::string body = pattern_body(pattern);
                        static const std::string root_prefix = "${WORKSPACE_ROOT}/";
                        if (body.rfind(root_prefix, 0) == 0) {
                            const std::string tail = body.substr(root_prefix.size());
                            const std::string filename = fs::path(tail).filename().string();
                            if (lockfile_names.count(filename) && tail.find('/') == std::string::npos) {
                                std::string normalized;
                                if (normalize_relative_pattern(tail, normalized)) {
                                    if (std::find(task.lockfile_inputs.begin(),
                                                  task.lockfile_inputs.end(), normalized) ==
                                        task.lockfile_inputs.end())
                                        task.lockfile_inputs.push_back(normalized);
                                    consumed = true;
                                }
                            }
                        }
                    }
                    if (!consumed) remaining_inputs.push_back(pattern);
                }
                task.inputs = std::move(remaining_inputs);
                if (!task.lockfile_inputs.empty()) {
                    std::vector<std::string> transformed_lockfiles;
                    for (const auto& item : task.lockfile_inputs) {
                        std::string normalized;
                        if (item.rfind("${WORKSPACE_ROOT}/", 0) == 0) {
                            if (!normalize_relative_pattern(item.substr(18), normalized)) {
                                error = "invalid lockfile input '" + item + "'";
                                return false;
                            }
                        } else if (!normalize_relative_pattern(item, normalized)) {
                            error = "invalid lockfile input '" + item + "'";
                            return false;
                        }
                        if (std::find(transformed_lockfiles.begin(), transformed_lockfiles.end(),
                                      normalized) == transformed_lockfiles.end())
                            transformed_lockfiles.push_back(normalized);
                    }
                    task.lockfile_inputs = std::move(transformed_lockfiles);
                }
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
    for (const auto& entry : expanded) {
        for (const auto& service : entry.second.services) {
            auto target = expanded.find(service);
            const TaskDefinition* def = target != expanded.end() ? &target->second : nullptr;
            if (def == nullptr) {
                const auto root_task = config.tasks.find(service);
                if (root_task != config.tasks.end()) def = &root_task->second;
            }
            if (def == nullptr) {
                error = "task '" + entry.first + "' references unknown service '" + service + "'";
                return false;
            }
            if (!def->persistent) {
                error = "task '" + entry.first + "' service '" + service +
                        "' is not a persistent task";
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

namespace {
std::string slugify_item(const std::string& item) {
    std::string slug;
    for (unsigned char c : item) {
        if (std::isalnum(c) || c == '-' || c == '_' || c == '.') slug.push_back(static_cast<char>(c));
        else slug.push_back('_');
    }
    while (!slug.empty() && slug.front() == '.') slug.erase(slug.begin());
    if (slug.empty()) slug = "item";
    return slug;
}

std::string substitute_expand_placeholders(const std::string& value, const std::string& item,
                                           const std::string& slug, std::size_t index,
                                           const std::string& stem = {},
                                           const std::string& junit = {},
                                           const std::string& json = {}) {
    std::string out = value;
    auto replace_all = [&](const std::string& needle, const std::string& replacement) {
        if (replacement.empty()) return;
        std::size_t position = 0;
        while ((position = out.find(needle, position)) != std::string::npos) {
            out.replace(position, needle.size(), replacement);
            position += replacement.size();
        }
    };
    replace_all("{junit}", junit);
    replace_all("{json}", json);
    replace_all("{item}", item);
    replace_all("{slug}", slug);
    replace_all("{stem}", stem);
    replace_all("{index}", std::to_string(index));
    return out;
}

bool collect_expand_files(const fs::path& root, const std::vector<std::string>& patterns,
                          std::vector<std::string>& items, std::string& error) {
    std::set<std::string> found;
    std::error_code ec;
    for (const auto& raw_pattern : patterns) {
        if (raw_pattern.size() > 1 && raw_pattern.front() == '!') continue;
        const auto segments = [&]() {
            std::vector<std::string> parts;
            std::size_t start = 0;
            while (start <= raw_pattern.size()) {
                const std::size_t slash = raw_pattern.find('/', start);
                const std::size_t end = slash == std::string::npos ? raw_pattern.size() : slash;
                if (end > start) parts.push_back(raw_pattern.substr(start, end - start));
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
        if (!fs::exists(base, ec)) continue;
        if (!fs::is_directory(base, ec)) {
            const std::string relative = base.lexically_relative(root).generic_string();
            if (match_relative_pattern(raw_pattern, relative)) found.insert(relative);
            continue;
        }
        fs::recursive_directory_iterator it(base, fs::directory_options::skip_permission_denied, ec), end;
        if (ec) {
            error = "cannot scan expand pattern '" + raw_pattern + "': " + ec.message();
            return false;
        }
        for (; !ec && it != end; it.increment(ec)) {
            const auto status = it->symlink_status(ec);
            const std::string filename = it->path().filename().string();
            if (fs::is_directory(status) && !fs::is_symlink(status) &&
                (filename == ".git" || filename == ".nift" || filename == "node_modules")) {
                it.disable_recursion_pending();
                continue;
            }
            if (fs::is_directory(status) && !fs::is_symlink(status)) continue;
            const std::string relative = it->path().lexically_relative(root).generic_string();
            if (!match_relative_pattern(raw_pattern, relative)) continue;
            if (path_is_excluded(patterns, relative)) continue;
            found.insert(relative);
        }
    }
    for (const auto& item : found) items.push_back(item);
    return true;
}

bool discover_test_items(const fs::path& root, const std::string& framework,
                         const std::vector<std::string>& patterns,
                         std::vector<std::string>& items, std::string& error) {
    std::vector<std::string> files;
    if (!collect_expand_files(root, patterns, files, error)) return false;
    if (framework == "ctest") {
        std::set<std::string> found;
        static const std::regex add_test_re(R"re(add_test\s*\(\s*(?:NAME\s+)?(?:"([^"]+)"|'([^']+)'|([^\s\)]+)))re");
        for (const auto& file : files) {
            const auto text = filesystem::read_file_checked(root / file);
            if (!text) continue;
            for (std::sregex_iterator it(text->begin(), text->end(), add_test_re), end; it != end; ++it) {
                std::string name = (*it)[1].matched ? (*it)[1].str() :
                                   ((*it)[2].matched ? (*it)[2].str() : (*it)[3].str());
                if (name.empty() || name.find('$') != std::string::npos || name.find('{') != std::string::npos ||
                    name.find(' ') != std::string::npos)
                    continue;
                found.insert(name);
            }
        }
        if (found.empty()) {
            error = "splitTests framework 'ctest' found no add_test entries; declare items or patterns";
            return false;
        }
        items.assign(found.begin(), found.end());
        return true;
    }
    if (framework == "gtest") {
        std::set<std::string> found;
        static const std::regex test_re(R"(\bTEST(?:_F|_P|_TYPED)?\s*\(\s*([A-Za-z_][A-Za-z0-9_]*)\s*,\s*([A-Za-z_][A-Za-z0-9_]*))");
        for (const auto& file : files) {
            const auto text = filesystem::read_file_checked(root / file);
            if (!text) continue;
            for (std::sregex_iterator it(text->begin(), text->end(), test_re), end; it != end; ++it)
                found.insert((*it)[1].str() + "." + (*it)[2].str());
        }
        if (found.empty()) {
            error = "splitTests framework 'gtest' found no TEST macros; declare items or patterns";
            return false;
        }
        items.assign(found.begin(), found.end());
        return true;
    }
    if (framework == "dotnet") {
        std::set<std::string> found;
        static const std::regex namespace_re(R"(\bnamespace\s+([A-Za-z_][A-Za-z0-9_.]*))");
        static const std::regex class_re(R"(\b(?:class|struct)\s+([A-Za-z_][A-Za-z0-9_]*))");
        static const std::regex method_re(R"((?:public|private|protected|internal)?\s*(?:static\s+)?(?:async\s+)?(?:Task(?:<[^>]+>)?|void)\s+([A-Za-z_][A-Za-z0-9_]*)\s*\()");
        for (const auto& file : files) {
            const auto text = filesystem::read_file_checked(root / file);
            if (!text) continue;
            std::string current_namespace, current_class;
            bool pending_test = false;
            std::istringstream in(*text);
            std::string line;
            while (std::getline(in, line)) {
                const std::string trimmed = trim_copy(line);
                std::smatch match;
                if (std::regex_search(trimmed, match, namespace_re)) current_namespace = match[1].str();
                if (std::regex_search(trimmed, match, class_re)) current_class = match[1].str();
                if (!trimmed.empty() && trimmed.front() == '[' &&
                    (trimmed.find("Fact") != std::string::npos || trimmed.find("Theory") != std::string::npos ||
                     trimmed.find("Test") != std::string::npos || trimmed.find("TestMethod") != std::string::npos)) {
                    pending_test = true;
                    continue;
                }
                if (pending_test && std::regex_search(trimmed, match, method_re)) {
                    std::string name;
                    if (!current_namespace.empty()) name += current_namespace + ".";
                    if (!current_class.empty()) name += current_class + ".";
                    name += match[1].str();
                    if (match[1].str() != current_class && match[1].str().rfind("Test", 0) != 0)
                        found.insert(name);
                    pending_test = false;
                }
            }
        }
        if (found.empty()) {
            error = "splitTests framework 'dotnet' found no test methods; declare items or patterns";
            return false;
        }
        items.assign(found.begin(), found.end());
        return true;
    }
    // Other frameworks are file-based: collect matching files.
    items = files;
    return true;
}

bool validate_expanded_pattern(const std::string& pattern, bool outputs, const std::string& task,
                               std::string& error) {
    if (pattern.empty()) {
        error = "expanded task '" + task + "' produced an empty path pattern";
        return false;
    }
    const bool excluded = pattern.size() > 1 && pattern.front() == '!';
    const std::string body = excluded ? pattern.substr(1) : pattern;
    std::string normalized;
    if (!normalize_relative_pattern(body, normalized)) {
        error = "expanded task '" + task + "' produced an invalid path '" + pattern + "'";
        return false;
    }
    if (outputs && is_private_task_path(normalized)) {
        error = "expanded task '" + task + "' output '" + pattern +
                "' cannot refer to Nift or Git metadata";
        return false;
    }
    return true;
}
} // namespace

bool expand_dynamic_tasks(const fs::path& root, ::Config& config, std::string& error) {
    std::vector<std::string> names;
    for (const auto& entry : config.tasks)
        if (entry.second.expand_enabled || entry.second.split_tests_enabled)
            names.push_back(entry.first);
    for (const auto& original_name : names) {
        TaskDefinition original = config.tasks.at(original_name);
        if (original.split_tests_enabled) {
            original.expand_enabled = true;
            if (original.expand_items.empty() && original.expand_from_files.empty() &&
                original.expand_from_json.empty()) {
                original.expand_items = original.split_tests_items;
                original.expand_from_files = original.split_tests_patterns;
            }
            if (original.command.empty() && original.script.empty()) {
                if (!original.split_tests_command.empty()) {
                    original.command = original.split_tests_command;
                } else if (original.split_tests_framework == "pytest") {
                    original.command = "pytest -q {item}";
                } else if (original.split_tests_framework == "jest") {
                    original.command = "jest {item}";
                } else if (original.split_tests_framework == "vitest") {
                    original.command = "vitest run {item}";
                } else if (original.split_tests_framework == "playwright") {
                    original.command = "playwright test {item}";
                } else if (original.split_tests_framework == "cargo") {
                    original.command = "cargo test --test {stem}";
                } else if (original.split_tests_framework == "ctest") {
                    original.command = "ctest --test-dir build --output-on-failure -R '^{item}$'";
                } else if (original.split_tests_framework == "gtest") {
                    original.command = "./build/tests --gtest_filter={item}*";
                } else if (original.split_tests_framework == "dotnet") {
                    original.command = "dotnet test --filter FullyQualifiedName~{item}";
                }
            }
            if (original.expand_items.empty() && original.expand_from_files.empty() &&
                original.expand_from_json.empty()) {
                if (original.split_tests_framework == "pytest") {
                    original.expand_from_files = {"tests/**/test_*.py", "tests/**/*_test.py"};
                } else if (original.split_tests_framework == "jest" ||
                           original.split_tests_framework == "vitest") {
                    original.expand_from_files = {"**/*.test.js", "**/*.spec.js",
                                                  "**/*.test.ts", "**/*.spec.ts"};
                } else if (original.split_tests_framework == "playwright") {
                    original.expand_from_files = {"**/*.spec.ts", "**/*.spec.js"};
                } else if (original.split_tests_framework == "cargo") {
                    original.expand_from_files = {"tests/*.rs"};
                } else if (original.split_tests_framework == "ctest") {
                    original.expand_from_files = {"**/CMakeLists.txt", "**/CTestTestfile.cmake"};
                } else if (original.split_tests_framework == "gtest") {
                    original.expand_from_files = {"tests/**/*.cpp", "tests/**/*.cc",
                                                  "**/*_test.cpp", "**/*_test.cc",
                                                  "!**/build/**", "!**/node_modules/**"};
                } else if (original.split_tests_framework == "dotnet") {
                    original.expand_from_files = {"**/*.cs", "!**/obj/**", "!**/bin/**",
                                                  "!**/node_modules/**"};
                } else {
                    error = "splitTests framework '" + original.split_tests_framework +
                            "' requires explicit items, patterns or fromJson for " +
                            original_name;
                    return false;
                }
            }
            if (original.inputs.empty()) {
                if (original.split_tests_framework == "ctest" ||
                    original.split_tests_framework == "gtest" ||
                    original.split_tests_framework == "dotnet") {
                    original.inputs = original.split_tests_patterns.empty()
                        ? original.expand_from_files : original.split_tests_patterns;
                    original.inputs.erase(
                        std::remove_if(original.inputs.begin(), original.inputs.end(),
                                       [](const std::string& item) {
                                           return item.size() > 1 && item.front() == '!';
                                       }),
                        original.inputs.end());
                } else {
                    original.inputs = original.split_tests_inputs.empty()
                        ? std::vector<std::string>{"{item}"} : original.split_tests_inputs;
                }
            }
            if (original.outputs.empty()) original.outputs = original.split_tests_outputs;
            if (!original.cache_explicit) original.cache = true;
        }
        if (!original.expand_enabled) continue;
        std::vector<std::string> items = original.expand_items;
        if (!original.expand_from_json.empty()) {
            json::Document document;
            std::string json_error;
            if (!load_json_file(root / original.expand_from_json, document, json_error)) {
                error = "cannot read expand fromJson '" + original.expand_from_json + "'" +
                        (json_error.empty() ? "" : ": " + json_error);
                return false;
            }
            const json::Document* array = nullptr;
            if (document.is_array()) array = &document;
            else if (document.is_object() && document.has("items") &&
                     document["items"].is_array()) array = &document["items"];
            else error = "expand fromJson '" + original.expand_from_json +
                         "' must be an array or contain an items array";
            if (array == nullptr) return false;
            for (const auto& item : array->array) {
                std::string value;
                if (item.is_string()) value = item.string;
                else if (item.is_object()) {
                    for (const char* field : {"name", "id", "item", "path"}) {
                        if (item.has(field) && item[field].is_string()) {
                            value = item[field].string;
                            break;
                        }
                    }
                }
                if (value.empty()) {
                    error = "expand fromJson items must be non-empty strings or objects with name/id/item/path";
                    return false;
                }
                if (std::find(items.begin(), items.end(), value) == items.end())
                    items.push_back(value);
            }
            if (std::find(original.inputs.begin(), original.inputs.end(),
                          original.expand_from_json) == original.inputs.end())
                original.inputs.push_back(original.expand_from_json);
        }
        if (!original.expand_from_files.empty()) {
            std::vector<std::string> file_items;
            const std::string& framework = original.split_tests_framework;
            if (original.split_tests_enabled &&
                (framework == "ctest" || framework == "gtest" || framework == "dotnet")) {
                if (!discover_test_items(root, framework, original.expand_from_files,
                                         file_items, error))
                    return false;
            } else if (!collect_expand_files(root, original.expand_from_files, file_items, error)) {
                return false;
            }
            for (const auto& item : file_items)
                if (std::find(items.begin(), items.end(), item) == items.end())
                    items.push_back(item);
        }
        if (items.empty()) {
            error = "task '" + original_name + "' expand matched no items";
            return false;
        }
        std::vector<TaskDefinition> parts;
        std::vector<std::string> part_names;
        std::map<std::string, std::string> output_owner;
        std::set<std::string> used_part_names;
        std::vector<std::string> display_items;
        display_items.reserve(items.size());
        std::map<std::string, std::size_t> slug_counts;
        for (const auto& raw_item : items) {
            std::string item = raw_item;
            if (!original.project_path.empty() && item.rfind(original.project_path + "/", 0) == 0)
                item = item.substr(original.project_path.size() + 1);
            display_items.push_back(item);
            ++slug_counts[slugify_item(item)];
        }
        for (std::size_t index = 0; index < items.size(); ++index) {
            const std::string& raw_item = items[index];
            const std::string item = display_items[index];
            const std::string slug = slugify_item(item);
            std::string stem = fs::path(item).filename().string();
            const std::size_t dot = stem.rfind('.');
            if (dot != std::string::npos && dot > 0) stem = stem.substr(0, dot);
            std::string stable_suffix = slug;
            std::string candidate_name = original_name + "#" + stable_suffix;
            if (slug_counts[slug] > 1 || used_part_names.count(candidate_name) ||
                config.tasks.count(candidate_name)) {
                const auto digest = nift::crypto::sha256_hex(
                    nift::crypto::sha256_bytes(raw_item.data(), raw_item.size()));
                stable_suffix = slug + "-" + digest.substr(0, 8);
                candidate_name = original_name + "#" + stable_suffix;
            }
            while (used_part_names.count(candidate_name) || config.tasks.count(candidate_name)) {
                candidate_name += "-x";
            }
            used_part_names.insert(candidate_name);
            TaskDefinition part = original;
            part.expand_enabled = false;
            part.expand_items.clear();
            part.expand_from_files.clear();
            part.expand_from_json.clear();
            part.aggregate_only = false;
            part.name = candidate_name;
            part.split_parent = original_name;
            part.split_item = item;
            const std::string part_junit = substitute_expand_placeholders(
                original.split_junit_template, item, slug, index, stem);
            const std::string part_json = substitute_expand_placeholders(
                original.split_json_template, item, slug, index, stem);
            part.split_junit_template = part_junit;
            part.split_json_template = part_json;
            auto substitute = [&](std::string value) {
                return substitute_expand_placeholders(value, item, slug, index, stem,
                                                      part_junit, part_json);
            };
            if (part.has_command()) part.command = substitute(part.command);
            if (part.is_script()) part.script = substitute(part.script);
            if (!part.cwd.empty()) part.cwd = substitute(part.cwd);
            for (auto& arg : part.args) arg = substitute(arg);
            for (auto& item_env : part.env) item_env.second = substitute(item_env.second);
            for (auto& probe : part.toolchain) probe = substitute(probe);
            for (auto& probe : part.toolchain_refs) probe = substitute(probe);
            if (!part.readiness_command.empty()) part.readiness_command = substitute(part.readiness_command);
            auto output_for_template = [&](const std::string& rel) {
                if (rel.empty()) return rel;
                std::string normalized;
                if (!normalize_relative_pattern(rel, normalized)) return rel;
                if (!part.cwd.empty() && !part.cwd.empty() && normalized.rfind(part.cwd + "/", 0) != 0)
                    return part.cwd + "/" + normalized;
                return normalized;
            };
            const std::string junit_output = output_for_template(part_junit);
            const std::string json_output = output_for_template(part_json);
            if (!junit_output.empty() &&
                std::find(part.outputs.begin(), part.outputs.end(), junit_output) == part.outputs.end())
                part.outputs.push_back(junit_output);
            if (!json_output.empty() &&
                std::find(part.outputs.begin(), part.outputs.end(), json_output) == part.outputs.end())
                part.outputs.push_back(json_output);
            for (auto& pattern : part.inputs) {
                pattern = substitute(pattern);
                if (!validate_expanded_pattern(pattern, false, part.name, error)) return false;
            }
            for (auto& pattern : part.outputs) {
                pattern = substitute(pattern);
                if (!validate_expanded_pattern(pattern, true, part.name, error)) return false;
                if (!pattern_is_exclusion(pattern)) {
                    const auto existing = output_owner.find(pattern);
                    if (existing != output_owner.end()) {
                        error = "expanded tasks '" + existing->second + "' and '" + part.name +
                                "' share output pattern '" + pattern + "'";
                        return false;
                    }
                    output_owner[pattern] = part.name;
                }
            }
            if (part.is_script()) {
                std::string normalized;
                if (!normalize_relative_pattern(part.script, normalized)) {
                    error = "expanded task '" + part.name + "' produced invalid script path";
                    return false;
                }
            }
            if (!part.cwd.empty()) {
                std::string normalized;
                if (!normalize_relative_pattern(part.cwd, normalized)) {
                    error = "expanded task '" + part.name + "' produced invalid cwd";
                    return false;
                }
            }
            part_names.push_back(part.name);
            parts.push_back(std::move(part));
        }
        TaskDefinition aggregator = original;
        aggregator.expand_enabled = false;
        aggregator.expand_items.clear();
        aggregator.expand_from_files.clear();
        aggregator.expand_from_json.clear();
        aggregator.split_tests_enabled = false;
        aggregator.split_tests_patterns.clear();
        aggregator.split_tests_items.clear();
        aggregator.split_tests_command.clear();
        aggregator.split_tests_inputs.clear();
        aggregator.split_tests_outputs.clear();
        aggregator.split_parent = original_name;
        aggregator.aggregate_only = true;
        aggregator.command.clear();
        aggregator.script.clear();
        aggregator.inputs.clear();
        aggregator.outputs.clear();
        aggregator.env.clear();
        aggregator.env_inputs.clear();
        aggregator.toolchain.clear();
        aggregator.toolchain_refs.clear();
        aggregator.external_inputs.clear();
        aggregator.services.clear();
        aggregator.cache = false;
        aggregator.persistent = false;
        aggregator.readiness_command.clear();
        for (const auto& part_name : part_names)
            aggregator.depends_on.push_back(part_name);
        aggregator.depends_on.erase(
            std::unique(aggregator.depends_on.begin(), aggregator.depends_on.end()),
            aggregator.depends_on.end());
        config.tasks.erase(original_name);
        config.tasks[original_name] = aggregator;
        for (auto& part : parts) config.tasks[part.name] = std::move(part);
    }
    return true;
}

bool collect_affected_changed_files(const fs::path& root,
                                    const AffectedFilesOptions& options,
                                    std::vector<std::string>& changed,
                                    std::string& error) {
    changed.clear();
    error.clear();
    std::unordered_set<std::string> changed_seen;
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
            if (changed_seen.insert(normalized).second)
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
        if (changed_seen.insert(normalized).second)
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
    for (const auto& lockfile : task.lockfile_inputs)
        if (changed == lockfile) return true;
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
