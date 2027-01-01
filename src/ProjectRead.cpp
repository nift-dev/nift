#ifndef _WIN32
#include <dirent.h>
#else
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include "ProjectRead.h"
#include "FileSystem.h"
#include "JsonFile.h"
#include "tasks/TaskModel.h"
#include <minify/Minify.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <thread>
#include <chrono>
#include <cstdio>
#ifndef _WIN32
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/file.h>
#include <signal.h>
#endif
#include <cctype>
#include <cerrno>
#include <limits>
#include <cstring>
#include <set>
#include <unordered_set>

namespace fs = std::filesystem;

namespace {

bool string_field(const json::Document& object, const std::string& key, std::string& destination) {
    if (object.has(key) && object[key].is_string()) destination = object[key].string;
    return !object.has(key) || object[key].is_string();
}

} // namespace

namespace project_read {

std::string mapped_name(const TrackedInfo& info) {
    std::string name = info.name;
    if (name == "/") name = "index";
    else if (!name.empty() && name.back() == '/') name += "index";
    return name;
}

namespace {
// POSIX fast relative path helpers for tracked.json validation. They return an
// empty string for non-trivial spellings so the filesystem lexical-normalising
// path remains the fallback. Avoids ~3 std::filesystem::path constructions per
// tracked entry on project open (166k entries = ~500k path splits).
#ifndef _WIN32
bool simple_dir_string(const std::string& directory, std::string& normalized) {
    if (directory.empty() || directory.front() == '/' || directory.find('\\') != std::string::npos) return false;
    normalized.clear();
    normalized.reserve(directory.size() + 1);
    std::size_t start = 0;
    while (start < directory.size()) {
        const std::size_t slash = directory.find('/', start);
        const std::size_t end = slash == std::string::npos ? directory.size() : slash;
        const std::string_view segment(directory.data() + start, end - start);
        if (segment.empty() || segment == "." || segment == "..") return false;
        normalized += segment;
        normalized.push_back('/');
        if (slash == std::string::npos) break;
        start = slash + 1;
    }
    return !normalized.empty();
}
#endif

bool simple_relative_string(const std::string& path) {
    if (path.empty() || path.front() == '/' || path.find('\\') != std::string::npos) return false;
    std::size_t start = 0;
    while (start <= path.size()) {
        const std::size_t slash = path.find('/', start);
        const std::size_t end = slash == std::string::npos ? path.size() : slash;
        const std::string_view segment(path.data() + start, end - start);
        if (segment.empty() || segment == "." || segment == "..") return false;
        if (slash == std::string::npos) break;
        start = slash + 1;
    }
    return true;
}

bool simple_tracked_name(const std::string& name) {
    if (name == "/") return true;
    if (name.empty() || name.front() == '/' || name.find('\\') != std::string::npos) return false;
    std::size_t end = name.size();
    if (name.back() == '/') --end;
    if (end == 0) return false;
    std::size_t start = 0;
    while (start < end) {
        const std::size_t slash = name.find('/', start);
        const std::size_t stop = (slash == std::string::npos || slash >= end) ? end : slash;
        const std::string_view segment(name.data() + start, stop - start);
        if (segment.empty() || segment == "." || segment == "..") return false;
        if (stop == end) break;
        start = stop + 1;
    }
    return true;
}
}

fs::path content_path_of(const fs::path& root, const Config& config, const TrackedInfo& info) {
    return root / config.content_dir / (mapped_name(info) + (info.content_ext_value().empty() ? config.content_ext : info.content_ext_value()));
}

fs::path output_path_of(const fs::path& root, const Config& config, const TrackedInfo& info) {
    return root / config.output_dir / (mapped_name(info) + (info.output_ext_value().empty() ? config.output_ext : info.output_ext_value()));
}

fs::path pagination_output_path_of(const fs::path& root, const Config& config, const TrackedInfo& info, std::size_t page) {
    if (page <= 1) return output_path_of(root, config, info);
    const std::string extension = info.output_ext_value().empty() ? config.output_ext : info.output_ext_value();
    if (info.name == "/" || (!info.name.empty() && info.name.back() == '/')) {
        const fs::path primary = output_path_of(root, config, info);
        return primary.parent_path() / (std::to_string(page) + extension);
    }
    const fs::path primary = output_path_of(root, config, info);
    return primary.parent_path() / (primary.stem().generic_string() + "-" + std::to_string(page) + extension);
}

std::string relative_of(const fs::path& root, const fs::path& path) {
    const fs::path normalized = path.lexically_normal();
    const fs::path relative_path = normalized.lexically_relative(root.lexically_normal());
    return relative_path.empty() ? normalized.generic_string() : relative_path.generic_string();
}

bool valid_contract_name(const std::string& name) {
    if (name.empty()) return false;
    if (!(std::isalpha(static_cast<unsigned char>(name[0])) || name[0] == '_')) return false;
    return std::all_of(name.begin() + 1, name.end(), [](char c) {
        return std::isalnum(static_cast<unsigned char>(c)) || c == '_';
    });
}

bool reserved_contract_name(const std::string& name) {
    static const std::unordered_set<std::string> names = {
        "title", "name", "content-path", "output-path", "template-path",
        "build-timezone", "build-time", "build-UTC-time", "build-date",
        "build-UTC-date", "build-YYYY", "build-YY", "build-OS", "loop"
    };
    return names.count(name) != 0;
}

bool valid_tracked_name(const std::string& name) {
    if (name == "/") return true;
    if (name.empty()) return false;
    const fs::path path(name);
    return !path.is_absolute() && !filesystem::has_parent_component(name);
}

bool load_config(const fs::path& root, Config& config, std::string& error) {
    const fs::path path = root / ".nift/config.json";
    // A root without .nift/config.json is not a Nift project at all; it must
    // never be reported as a config diagnostic (no global config participates).
    if (!filesystem::path_exists(path)) {
        error = "not a Nift project";
        return false;
    }
    json::Document document;
    json::Document empty_config = json::Document::make_object();
    std::string parse_error;
    if (!load_json_file(path, document, parse_error) || !document.is_object()) {
        error = "invalid project config" + (parse_error.empty() ? "" : " (" + parse_error + ")");
        return false;
    }
    // DX2: a tasks-only `.nift/config.json` is accepted for `nift run`; the
    // established project commands keep their `config` object.
    const bool has_config = document.has("config");
    bool has_tasks = document.has("tasks") && document["tasks"].is_object();
    if (!has_config) {
        static const std::set<std::string> task_sections = {
            "inputSets", "outputSets", "toolchains", "externalInputs",
            "workspace", "resources"
        };
        for (const auto& entry : document.object)
            if (task_sections.count(entry.first)) has_tasks = true;
    }
    if ((has_config && !document["config"].is_object()) ||
        (!has_config && !has_tasks)) {
        error = "invalid project config";
        return false;
    }
    config.tasks_only = !has_config;
    if (!has_config) {
        static const std::set<std::string> top_level_task_keys = {
            "tasks", "inputSets", "outputSets", "toolchains", "externalInputs",
            "workspace", "resources"
        };
        for (const auto& entry : document.object)
            if (!top_level_task_keys.count(entry.first)) {
                error = "unknown config key '" + entry.first + "'";
                return false;
            }
    }

    const auto& value = has_config ? document["config"] : empty_config;
    if (!string_field(value, "content-dir", config.content_dir) ||
        !string_field(value, "content-ext", config.content_ext) ||
        !string_field(value, "output-dir", config.output_dir) ||
        !string_field(value, "output-ext", config.output_ext) ||
        !string_field(value, "default-template", config.default_template) ||
        !string_field(value, "incremental-mode", config.incremental_mode) ||
        !string_field(value, "template-engine", config.template_engine)) {
        error = "config string fields must contain JSON strings";
        return false;
    }

    if (config.content_dir.empty()) {
        error = "content-dir must be non-empty";
        return false;
    }
    if (!filesystem::valid_extension(config.content_ext) || !filesystem::valid_extension(config.output_ext)) {
        error = "content-ext and output-ext must begin with '.' and cannot contain path separators";
        return false;
    }

    if (value.has("build-threads")) {
        if (!value["build-threads"].is_number() || !std::isfinite(value["build-threads"].num) ||
            std::floor(value["build-threads"].num) != value["build-threads"].num ||
            value["build-threads"].num < static_cast<double>(std::numeric_limits<int>::min()) ||
            value["build-threads"].num > static_cast<double>(std::numeric_limits<int>::max())) {
            error = "build-threads must be an integer";
            return false;
        }
        config.build_threads = value["build-threads"].as_int();
    }

    config.contracts.clear();
    if (value.has("contracts")) {
        if (!value["contracts"].is_object()) {
            error = "contracts must be an object mapping names to project-relative JSON paths";
            return false;
        }
        for (const auto& entry : value["contracts"].object) {
            const std::string& name = entry.first;
            const auto& source = entry.second;
            if (!valid_contract_name(name)) {
                error = "contract name '" + name + "' must be an identifier using letters, digits and underscores";
                return false;
            }
            if (reserved_contract_name(name)) {
                error = "contract name '" + name + "' conflicts with built-in metadata/reserved bindings";
                return false;
            }
            if (!source.is_string() || source.string.empty()) {
                error = "contract '" + name + "' must map to a non-empty JSON path string";
                return false;
            }
            config.contracts.emplace(name, source.string);
        }
    }

    auto load_source_list = [&](const char* key, std::vector<std::string>& out, const char* ext) -> bool {
        out.clear(); if (!value.has(key)) return true; if (!value[key].is_array()) { error = std::string(key) + " must be an array of paths"; return false; }
        for (const auto& item : value[key].array) { if (!item.is_string() || item.string.empty()) { error = std::string("every ") + key + " entry must be a non-empty path string"; return false; }
            fs::path p=(root/item.string).lexically_normal();
            if(p.extension()!=ext){error=std::string(key)+" entries must use "+ext+": "+item.string;return false;} out.push_back(item.string); } return true; };
    if (!load_source_list("schemas", config.schema_files, ".schema") || !load_source_list("taxonomies", config.taxonomy_files, ".tax")) return false;

    config.minify_exts.clear();
    if (value.has("minify-exts")) {
        if (!value["minify-exts"].is_array()) {
            error = "minify-exts must be an array of extension strings";
            return false;
        }
        for (const auto& item : value["minify-exts"].array) {
            if (!item.is_string() || !filesystem::valid_extension(item.string)) {
                error = "every minify-exts entry must be an extension string beginning with '.'";
                return false;
            }
            minify::Format format;
            if (!minify::format_for_extension(item.string, format)) {
                error = "unsupported minify-exts entry: " + item.string;
                return false;
            }
            std::string normalized_extension = item.string;
            std::transform(normalized_extension.begin(), normalized_extension.end(), normalized_extension.begin(),
                           [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            config.minify_exts.insert(std::move(normalized_extension));
        }
    }

    if (config.incremental_mode != "modified" && config.incremental_mode != "hash" &&
        config.incremental_mode != "hybrid" && config.incremental_mode != "hybrid-exp") {
        error = "incremental-mode must be modified, hash or hybrid (hybrid-exp is a legacy alias)";
        return false;
    }
    if (config.template_engine != "legacy" && config.template_engine != "vm" &&
        config.template_engine != "vm-strict") {
        error = "template-engine must be legacy, vm or vm-strict";
        return false;
    }

    static const std::vector<std::string> hook_keys = {"pre build","post build","pre build -all","post build -all","pre build --auto","post build --auto","pre build --repair","post build --repair"};
    for (const auto& key : hook_keys) if (value.has(key)) { if(!value[key].is_string()||value[key].string.empty()){error="build hook '"+key+"' must be a non-empty .f path string";return false;} config.build_hooks[key]=value[key].string; }

    // feature-site-dx: opt-in strict values and per-kind warning silencing.
    config.strict_values = false;
    if (value.has("strict-values")) {
        if (!value["strict-values"].is_bool()) { error = "strict-values must be true or false"; return false; }
        config.strict_values = value["strict-values"].boolean;
    }
    config.optional_content = false;
    if (value.has("optional-content")) {
        if (!value["optional-content"].is_bool()) { error = "optional-content must be true or false"; return false; }
        config.optional_content = value["optional-content"].boolean;
    }
    config.no_warn.clear();
    if (value.has("no-warn")) {
        if (!value["no-warn"].is_array()) { error = "no-warn must be an array of warning kinds"; return false; }
        for (const auto& item : value["no-warn"].array) {
            const auto& kinds = site_warning_kinds();
            if (!item.is_string() || (item.string != "all" && std::find(kinds.begin(), kinds.end(), item.string) == kinds.end())) {
                error = "unknown no-warn entry (expected all, unknown-directive, path-outside-output or unknown-value)";
                return false;
            }
            config.no_warn.insert(item.string);
        }
    }

    // Named task declarations. A string value remains the historical shell
    // command shorthand; an object value declares a structured task. Parsing
    // is pure configuration validation and performs no task discovery, cache
    // inspection or filesystem work during ordinary website builds.
    config.tasks.clear();
    const bool config_tasks = value.has("tasks");
    const bool top_tasks = document.has("tasks");
    if (config_tasks && top_tasks) {
        error = "tasks must be declared either in the config object or at the top level, not both";
        return false;
    }
    const json::Document* task_table = config_tasks ? &value["tasks"]
        : (top_tasks ? &document["tasks"] : nullptr);
    if (task_table != nullptr &&
        !nift::tasks::parse_task_table(*task_table, config.tasks, error)) {
        return false;
    }

    bool has_task_declarations = task_table != nullptr;
    if (!has_task_declarations) {
        for (const char* key : {"inputSets", "outputSets", "toolchains", "externalInputs", "workspace", "resources"})
            if (value.has(key) || document.has(key)) { has_task_declarations = true; break; }
    }
    if (has_task_declarations) {
        auto task_section = [&](const char* key) -> const json::Document* {
            const bool in_config = value.has(key);
            const bool in_top = document.has(key);
            if (in_config && in_top) {
                error = std::string(key) + " must be declared either in the config object or at the top level, not both";
                return nullptr;
            }
            if (in_config) return &value[key];
            if (in_top) return &document[key];
            return nullptr;
        };
        auto section_failed = [&]() { return !error.empty(); };
        const json::Document* input_sets_doc = task_section("inputSets");
        if (section_failed()) return false;
        const json::Document* output_sets_doc = task_section("outputSets");
        if (section_failed()) return false;
        const json::Document* toolchains_doc = task_section("toolchains");
        if (section_failed()) return false;
        const json::Document* external_doc = task_section("externalInputs");
        if (section_failed()) return false;
        const json::Document* workspace_doc = task_section("workspace");
        if (section_failed()) return false;
        const json::Document* resources_doc = task_section("resources");
        if (section_failed()) return false;
        if (!nift::tasks::detail::parse_string_table(input_sets_doc, "inputSets", config.input_sets, error) ||
            !nift::tasks::detail::parse_string_table(output_sets_doc, "outputSets", config.output_sets, error) ||
            !nift::tasks::detail::expand_pattern_sets(config.input_sets, "inputSets", error) ||
            !nift::tasks::detail::expand_pattern_sets(config.output_sets, "outputSets", error)) {
            return false;
        }
        auto validate_set_patterns = [&](const std::map<std::string, std::vector<std::string>>& sets,
                                         const char* label, bool outputs) -> bool {
            for (const auto& set_entry : sets) {
                for (const auto& item : set_entry.second) {
                    if (item.empty() || item.front() == '@') {
                        error = std::string(label) + " '" + set_entry.first + "' has an unresolved reference";
                        return false;
                    }
                    const bool excluded = item.front() == '!';
                    const std::string body = excluded ? item.substr(1) : item;
                    std::string normalized;
                    if (body.empty() || !nift::tasks::normalize_relative_pattern(body, normalized)) {
                        error = std::string(label) + " '" + set_entry.first + "' entry '" + item +
                                "' must be a relative path within the project";
                        return false;
                    }
                    if (outputs && nift::tasks::is_private_task_path(normalized)) {
                        error = std::string(label) + " '" + set_entry.first + "' output '" + item +
                                "' cannot refer to Nift or Git metadata";
                        return false;
                    }
                }
            }
            return true;
        };
        if (!validate_set_patterns(config.input_sets, "inputSets", false) ||
            !validate_set_patterns(config.output_sets, "outputSets", true) ||
            !nift::tasks::detail::resolve_task_pattern_sets(config.tasks, config.input_sets, config.output_sets, error) ||
            !nift::tasks::detail::parse_toolchains(toolchains_doc, config.toolchains, error) ||
            !nift::tasks::detail::parse_external_inputs(external_doc, config.external_inputs, error) ||
            !nift::tasks::detail::parse_workspace_config(workspace_doc, config.workspace, error) ||
            !nift::tasks::detail::parse_resource_capacities(resources_doc, config.resource_capacities, error)) {
            return false;
        }
        for (const auto& entry : config.toolchains) {
            for (const auto& ref : entry.second.external_inputs)
                if (!config.external_inputs.count(ref)) {
                    error = "toolchain '" + entry.first + "' references unknown external input '" + ref + "'";
                    return false;
                }
        }
        if (!config.toolchains.empty() || !config.external_inputs.empty()) {
            for (const auto& entry : config.tasks) {
                for (const auto& ref : entry.second.toolchain_refs)
                    if (!config.toolchains.count(ref)) {
                        error = "task '" + entry.first + "' references unknown toolchain '" + ref + "'";
                        return false;
                    }
                for (const auto& ref : entry.second.external_inputs)
                    if (!config.external_inputs.count(ref)) {
                        error = "task '" + entry.first + "' references unknown external input '" + ref + "'";
                        return false;
                    }
            }
        }
        if (config.workspace.enabled) {
            if (workspace_doc != nullptr && workspace_doc->has("resources")) {
                if (!nift::tasks::detail::parse_resource_capacities(
                        &(*workspace_doc)["resources"], config.workspace_resource_capacities, error))
                    return false;
            }
            if (!nift::tasks::detail::resolve_task_pattern_sets(
                    config.workspace.tasks, config.input_sets, config.output_sets, error))
                return false;
        }
        auto validate_named_resources = [&](const std::map<std::string, nift::tasks::TaskDefinition>& table) -> bool {
            for (const auto& entry : table) {
                for (const auto& resource : entry.second.resources.named) {
                    if (!config.resource_capacities.count(resource.first) &&
                        !config.workspace_resource_capacities.count(resource.first)) {
                        error = "task '" + entry.first + "' has unknown resource '" + resource.first + "'";
                        return false;
                    }
                }
            }
            return true;
        };
        if (config.resource_capacities.empty() && config.workspace_resource_capacities.empty()) {
            // Keep the v4.25 diagnostic text for undeclared named resources.
            for (auto& entry : config.tasks) {
                if (!entry.second.resources.named.empty()) {
                    error = "task '" + entry.first + "' has unknown resource '" +
                            entry.second.resources.named.begin()->first + "'";
                    return false;
                }
            }
        } else if (!validate_named_resources(config.tasks) ||
                   !validate_named_resources(config.workspace.tasks)) {
            return false;
        }

    } else {
        config.input_sets.clear();
        config.output_sets.clear();
        config.toolchains.clear();
        config.external_inputs.clear();
        config.workspace = nift::tasks::WorkspaceConfig{};
        config.resource_capacities.clear();
        config.workspace_resource_capacities.clear();
    }
    if (value.has("task-cache-dir")) {
        if (!value["task-cache-dir"].is_string() || value["task-cache-dir"].string.empty() ||
            value["task-cache-dir"].string.find('\0') != std::string::npos) {
            error = "task-cache-dir must be a non-empty string";
            return false;
        }
        config.task_cache_dir = value["task-cache-dir"].string;
    }
    if (value.has("task-cache-max-bytes")) {
        const auto& item = value["task-cache-max-bytes"];
        if (!item.is_number() || !std::isfinite(item.num) ||
            std::floor(item.num) != item.num || item.num < 0 ||
            item.num > static_cast<double>(std::numeric_limits<long long>::max())) {
            error = "task-cache-max-bytes must be a non-negative integer";
            return false;
        }
        config.task_cache_max_bytes = static_cast<long long>(item.num);
    }
    if (value.has("task-cache-retain-logs")) {
        if (!value["task-cache-retain-logs"].is_bool()) {
            error = "task-cache-retain-logs must be a boolean";
            return false;
        }
        config.task_cache_retain_logs = value["task-cache-retain-logs"].boolean;
    }
    if (value.has("task-cache-namespace")) {
        if (!value["task-cache-namespace"].is_string() ||
            value["task-cache-namespace"].string.find('\0') != std::string::npos) {
            error = "task-cache-namespace must be a string";
            return false;
        }
        config.task_cache_namespace = value["task-cache-namespace"].string;
    }
    if (value.has("task-workers")) {
        const auto& item = value["task-workers"];
        if (!item.is_number() || !std::isfinite(item.num) ||
            std::floor(item.num) != item.num || item.num < 0 || item.num > 4096) {
            error = "task-workers must be an integer between 0 and 4096";
            return false;
        }
        config.task_workers = static_cast<int>(item.num);
    }
    if (value.has("task-cpu-budget")) {
        const auto& item = value["task-cpu-budget"];
        if (!item.is_number() || !std::isfinite(item.num) ||
            std::floor(item.num) != item.num || item.num < 0 || item.num > 4096) {
            error = "task-cpu-budget must be an integer between 0 and 4096";
            return false;
        }
        config.task_cpu_budget = static_cast<int>(item.num);
    }
    if (value.has("task-memory-budget-mb")) {
        const auto& item = value["task-memory-budget-mb"];
        if (!item.is_number() || !std::isfinite(item.num) ||
            std::floor(item.num) != item.num || item.num < 0 ||
            item.num > static_cast<double>(std::numeric_limits<long long>::max())) {
            error = "task-memory-budget-mb must be a non-negative integer";
            return false;
        }
        config.task_memory_budget_mb = static_cast<long long>(item.num);
    }
    if (value.has("task-cache-worktrees")) {
        if (!value["task-cache-worktrees"].is_bool()) {
            error = "task-cache-worktrees must be a boolean";
            return false;
        }
        config.task_cache_worktrees = value["task-cache-worktrees"].boolean;
    }
    if (value.has("task-restore-workers")) {
        const auto& item = value["task-restore-workers"];
        if (!item.is_number() || !std::isfinite(item.num) ||
            std::floor(item.num) != item.num || item.num < 0 || item.num > 1024) {
            error = "task-restore-workers must be an integer between 0 and 1024";
            return false;
        }
        config.task_restore_workers = static_cast<int>(item.num);
    }
    if (value.has("task-cache-policy")) {
        if (!value["task-cache-policy"].is_string() || value["task-cache-policy"].string.empty()) {
            error = "task-cache-policy must be a non-empty string";
            return false;
        }
        config.task_cache_policy = value["task-cache-policy"].string;
    }
    if (value.has("task-remote-cache-url")) {
        if (!value["task-remote-cache-url"].is_string() ||
            value["task-remote-cache-url"].string.find('\0') != std::string::npos) {
            error = "task-remote-cache-url must be a string";
            return false;
        }
        config.task_remote_cache_url = value["task-remote-cache-url"].string;
    }
    if (value.has("task-remote-cache-namespace")) {
        if (!value["task-remote-cache-namespace"].is_string()) {
            error = "task-remote-cache-namespace must be a string";
            return false;
        }
        config.task_remote_cache_namespace = value["task-remote-cache-namespace"].string;
    }
    if (value.has("task-remote-cache-token-env")) {
        if (!value["task-remote-cache-token-env"].is_string() ||
            value["task-remote-cache-token-env"].string.empty()) {
            error = "task-remote-cache-token-env must be a non-empty string";
            return false;
        }
        config.task_remote_cache_token_env = value["task-remote-cache-token-env"].string;
    }
    if (value.has("task-remote-cache-ca")) {
        if (!value["task-remote-cache-ca"].is_string()) {
            error = "task-remote-cache-ca must be a string";
            return false;
        }
        config.task_remote_cache_ca = value["task-remote-cache-ca"].string;
    }
    if (value.has("task-remote-cache-signing-key-env")) {
        if (!value["task-remote-cache-signing-key-env"].is_string()) {
            error = "task-remote-cache-signing-key-env must be a string";
            return false;
        }
        config.task_remote_cache_signing_key_env = value["task-remote-cache-signing-key-env"].string;
    }
    if (value.has("task-remote-cache-sign-required")) {
        if (!value["task-remote-cache-sign-required"].is_bool()) {
            error = "task-remote-cache-sign-required must be a boolean";
            return false;
        }
        config.task_remote_cache_sign_required = value["task-remote-cache-sign-required"].boolean;
    }
    if (value.has("task-remote-cache-strict")) {
        if (!value["task-remote-cache-strict"].is_bool()) {
            error = "task-remote-cache-strict must be a boolean";
            return false;
        }
        config.task_remote_cache_strict = value["task-remote-cache-strict"].boolean;
    }
    if (value.has("task-remote-timeout-seconds")) {
        const auto& item = value["task-remote-timeout-seconds"];
        if (!item.is_number() || !std::isfinite(item.num) || std::floor(item.num) != item.num ||
            item.num < 1 || item.num > 3600) {
            error = "task-remote-timeout-seconds must be an integer between 1 and 3600";
            return false;
        }
        config.task_remote_timeout_seconds = static_cast<int>(item.num);
    }
    if (value.has("task-environment-mode")) {
        if (!value["task-environment-mode"].is_string()) {
            error = "task-environment-mode must be a string";
            return false;
        }
        config.task_env_mode = value["task-environment-mode"].string;
        if (config.task_env_mode != "inherit" && config.task_env_mode != "strict" &&
            config.task_env_mode != "passthrough") {
            error = "task-environment-mode must be inherit, strict or passthrough";
            return false;
        }
    }
    auto read_env_name_array = [&](const char* key, std::vector<std::string>& out) -> bool {
        if (!value.has(key)) return true;
        const auto& item = value[key];
        if (!item.is_array()) {
            error = std::string(key) + " must be an array of environment variable names";
            return false;
        }
        out.clear();
        for (const auto& entry : item.array) {
            if (!entry.is_string() || entry.string.empty() ||
                entry.string.find('=') != std::string::npos ||
                entry.string.find('\0') != std::string::npos) {
                error = std::string(key) + " entries must be valid environment variable names";
                return false;
            }
            out.push_back(entry.string);
        }
        return true;
    };
    if (!read_env_name_array("task-environment-allow", config.task_env_allow) ||
        !read_env_name_array("task-environment-passthrough", config.task_env_passthrough) ||
        !read_env_name_array("task-environment-secrets", config.task_env_secrets))
        return false;
    if (value.has("task-coordinator-url")) {
        if (!value["task-coordinator-url"].is_string() ||
            value["task-coordinator-url"].string.find('\0') != std::string::npos) {
            error = "task-coordinator-url must be a string";
            return false;
        }
        config.task_coordinator_url = value["task-coordinator-url"].string;
    }
    if (value.has("task-coordinator-token-env")) {
        if (!value["task-coordinator-token-env"].is_string() ||
            value["task-coordinator-token-env"].string.empty()) {
            error = "task-coordinator-token-env must be a non-empty string";
            return false;
        }
        config.task_coordinator_token_env = value["task-coordinator-token-env"].string;
    }
    if (value.has("task-coordinator-project")) {
        if (!value["task-coordinator-project"].is_string() ||
            value["task-coordinator-project"].string.empty()) {
            error = "task-coordinator-project must be a non-empty string";
            return false;
        }
        config.task_coordinator_project = value["task-coordinator-project"].string;
    }
    if (value.has("task-coordinator-timeout-seconds")) {
        const auto& item = value["task-coordinator-timeout-seconds"];
        if (!item.is_number() || !std::isfinite(item.num) || std::floor(item.num) != item.num ||
            item.num < 1 || item.num > 86400) {
            error = "task-coordinator-timeout-seconds must be an integer between 1 and 86400";
            return false;
        }
        config.task_coordinator_timeout_seconds = static_cast<int>(item.num);
    }
    if (value.has("task-coordinator-source-distribution")) {
        if (!value["task-coordinator-source-distribution"].is_bool()) {
            error = "task-coordinator-source-distribution must be a boolean";
            return false;
        }
        config.task_coordinator_source = value["task-coordinator-source-distribution"].boolean;
    }
    if (value.has("task-coordinator-poll-ms")) {
        const auto& item = value["task-coordinator-poll-ms"];
        if (!item.is_number() || !std::isfinite(item.num) || std::floor(item.num) != item.num ||
            item.num < 10 || item.num > 60000) {
            error = "task-coordinator-poll-ms must be an integer between 10 and 60000";
            return false;
        }
        config.task_coordinator_poll_ms = static_cast<int>(item.num);
    }
    if (value.has("task-remote-retries")) {
        const auto& item = value["task-remote-retries"];
        if (!item.is_number() || !std::isfinite(item.num) || std::floor(item.num) != item.num ||
            item.num < 0 || item.num > 20) {
            error = "task-remote-retries must be an integer between 0 and 20";
            return false;
        }
        config.task_remote_retries = static_cast<int>(item.num);
    }

    // Unknown config keys fail loudly, exactly like the CLI: a project must
    // never believe a setting is honoured when it is not.
    static constexpr std::string_view known_config_keys[] = {
        "content-dir", "content-ext", "output-dir", "output-ext",
        "default-template", "incremental-mode", "template-engine", "build-threads",
        "contracts", "minify-exts", "schemas", "taxonomies", "strict-values", "optional-content", "no-warn", "tasks",
        "task-cache-dir", "task-cache-max-bytes", "task-cache-retain-logs", "task-cache-namespace", "task-workers", "task-cpu-budget", "task-memory-budget-mb",
        "task-cache-worktrees", "task-restore-workers", "task-cache-policy",
        "task-remote-cache-url", "task-remote-cache-namespace", "task-remote-cache-token-env", "task-remote-cache-ca",
        "task-remote-cache-signing-key-env", "task-remote-cache-sign-required", "task-remote-cache-strict",
        "task-remote-timeout-seconds", "task-remote-retries",
        "task-environment-mode", "task-environment-allow", "task-environment-passthrough",
        "task-environment-secrets",
        "task-coordinator-url", "task-coordinator-token-env", "task-coordinator-project",
        "task-coordinator-timeout-seconds", "task-coordinator-poll-ms",
        "task-coordinator-source-distribution",
        "inputSets", "outputSets", "toolchains", "externalInputs", "workspace", "resources",
        "pre build", "post build", "pre build -all", "post build -all", "pre build --auto", "post build --auto", "pre build --repair", "post build --repair",
    };
    for (const auto& entry : value.object) {
        if (std::find(std::begin(known_config_keys), std::end(known_config_keys),
                      std::string_view(entry.first)) == std::end(known_config_keys)) {
            error = "unknown config key '" + entry.first + "'";
            return false;
        }
    }
    return true;
}


namespace {
// Fast path for the overwhelmingly common simple tracked.json shape:
// {"tracked":[{"name":"...","title":"...","template":"..."}, ...]}.
// Any other field, nesting, malformed syntax or non-simple spelling returns
// false and the complete generic JSON path below handles it unchanged.
class SimpleTrackedParser {
public:
    explicit SimpleTrackedParser(std::string_view input) : s_(input) {}
    bool parse(const fs::path& root, const Config& config, std::vector<TrackedInfo>& tracked,
               std::string& fast_content_dir, std::string& fast_output_dir, bool fast_dirs) {
        skip();
        if (!take('{')) return false;
        skip();
        std::string key;
        if (!string(key) || !take(':') || key != "tracked") return false;
        skip();
        if (!take('[')) return false;
        skip();
        if (take(']')) { skip(); return take('}') && at_end(); }
        while (true) {
            skip();
            if (!take('{')) return false;
            std::string name, title, template_path;
            bool have_name = false, have_title = false, have_template = false;
            skip();
            if (take('}')) return false;
            while (true) {
                skip();
                std::string field;
                if (!string(field) || !take(':')) return false;
                skip();
                if (field == "name") { if (!string(name)) return false; have_name = true; }
                else if (field == "title") { if (!string(title)) return false; have_title = true; }
                else if (field == "template") { if (!string(template_path)) return false; have_template = true; }
                else return false;
                skip();
                if (take('}')) break;
                if (!take(',')) return false;
            }
            if (!have_name || !have_title || !have_template) return false;
            if (!valid_tracked_name(name) || !simple_tracked_name(name)) return false;
            if (!template_path.empty() && !simple_relative_string(template_path)) return false;
            TrackedInfo info{std::move(name), std::move(title), std::move(template_path), {}};
            if (!info.template_path.empty()) {
                bool conflict = false;
                if (fast_dirs && simple_tracked_name(info.name) && simple_relative_string(info.template_path)) {
                    const std::string mapped = mapped_name(info);
                    conflict = fast_content_dir + mapped + config.content_ext == info.template_path ||
                               fast_output_dir + mapped + config.output_ext == info.template_path;
                } else {
                    const fs::path content = content_path_of(root, config, info).lexically_normal();
                    const fs::path output = output_path_of(root, config, info).lexically_normal();
                    const fs::path templ = (root / info.template_path).lexically_normal();
                    conflict = content == templ || output == templ;
                }
                if (conflict) return false;
            }
            tracked.emplace_back(std::move(info));
            skip();
            if (take(']')) break;
            if (!take(',')) return false;
        }
        skip();
        if (!take('}')) return false;
        skip();
        return at_end();
    }
    bool parse_single(const fs::path& root, const Config& config, TrackedInfo& out,
                      const std::string& fast_content_dir, const std::string& fast_output_dir, bool fast_dirs) {
        skip();
        if (!take('{')) return false;
        std::string name, title, template_path;
        bool have_name = false, have_title = false, have_template = false;
        skip();
        if (take('}')) return false;
        while (true) {
            skip();
            std::string field;
            if (!string(field) || !take(':')) return false;
            skip();
            if (field == "name") { if (!string(name)) return false; have_name = true; }
            else if (field == "title") { if (!string(title)) return false; have_title = true; }
            else if (field == "template") { if (!string(template_path)) return false; have_template = true; }
            else return false;
            skip();
            if (take('}')) break;
            if (!take(',')) return false;
        }
        if (!have_name || !have_title || !have_template) return false;
        if (!valid_tracked_name(name) || !simple_tracked_name(name)) return false;
        if (!template_path.empty() && !simple_relative_string(template_path)) return false;
        TrackedInfo info{std::move(name), std::move(title), std::move(template_path), {}};
        if (!info.template_path.empty()) {
            bool conflict = false;
            if (fast_dirs && simple_tracked_name(info.name) && simple_relative_string(info.template_path)) {
                const std::string mapped = mapped_name(info);
                conflict = fast_content_dir + mapped + config.content_ext == info.template_path ||
                           fast_output_dir + mapped + config.output_ext == info.template_path;
            } else {
                const fs::path content = content_path_of(root, config, info).lexically_normal();
                const fs::path output = output_path_of(root, config, info).lexically_normal();
                const fs::path templ = (root / info.template_path).lexically_normal();
                conflict = content == templ || output == templ;
            }
            if (conflict) return false;
        }
        out = std::move(info);
        skip();
        return at_end();
    }
private:
    std::string_view s_;
    std::size_t p_ = 0;
    bool at_end() const { return p_ == s_.size(); }
    void skip() { while (p_ < s_.size() && (s_[p_] == ' ' || s_[p_] == '\n' || s_[p_] == '\r' || s_[p_] == '\t')) ++p_; }
    bool take(char c) { if (p_ < s_.size() && s_[p_] == c) { ++p_; return true; } return false; }
    static int hex(char c) {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    }
    static void utf8(std::string& out, unsigned cp) {
        if (cp <= 0x7F) out.push_back(static_cast<char>(cp));
        else if (cp <= 0x7FF) { out.push_back(static_cast<char>(0xC0 | (cp >> 6))); out.push_back(static_cast<char>(0x80 | (cp & 0x3F))); }
        else if (cp <= 0xFFFF) { out.push_back(static_cast<char>(0xE0 | (cp >> 12))); out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F))); out.push_back(static_cast<char>(0x80 | (cp & 0x3F))); }
        else { out.push_back(static_cast<char>(0xF0 | (cp >> 18))); out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F))); out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F))); out.push_back(static_cast<char>(0x80 | (cp & 0x3F))); }
    }
    bool hex4(unsigned& cp) {
        if (p_ + 4 > s_.size()) return false;
        cp = 0;
        for (int i = 0; i < 4; ++i) { int d = hex(s_[p_++]); if (d < 0) return false; cp = (cp << 4) | static_cast<unsigned>(d); }
        return true;
    }
    bool string(std::string& out) {
        if (!take('"')) return false;
        out.clear();
        while (p_ < s_.size()) {
            unsigned char c = static_cast<unsigned char>(s_[p_++]);
            if (c == '"') return true;
            if (c == '\\') {
                if (p_ >= s_.size()) return false;
                char e = s_[p_++];
                switch (e) {
                    case '"': out.push_back('"'); break;
                    case '\\': out.push_back('\\'); break;
                    case '/': out.push_back('/'); break;
                    case 'b': out.push_back('\b'); break;
                    case 'f': out.push_back('\f'); break;
                    case 'n': out.push_back('\n'); break;
                    case 'r': out.push_back('\r'); break;
                    case 't': out.push_back('\t'); break;
                    case 'u': {
                        unsigned cp = 0;
                        if (!hex4(cp)) return false;
                        if (cp >= 0xD800 && cp <= 0xDBFF) {
                            if (p_ + 2 > s_.size() || s_[p_] != '\\' || s_[p_ + 1] != 'u') return false;
                            p_ += 2; unsigned low = 0;
                            if (!hex4(low) || low < 0xDC00 || low > 0xDFFF) return false;
                            cp = 0x10000 + ((cp - 0xD800) << 10) + (low - 0xDC00);
                        } else if (cp >= 0xDC00 && cp <= 0xDFFF) return false;
                        utf8(out, cp); break;
                    }
                    default: return false;
                }
            } else if (c < 0x20) return false;
            else out.push_back(static_cast<char>(c));
        }
        return false;
    }
};

static std::size_t large_project_threshold() {
    static const std::size_t value = [] {
        const char* setting = std::getenv("NIFT_INFO_PACK_THRESHOLD");
        if (setting && *setting) {
            char* end = nullptr; unsigned long parsed = std::strtoul(setting, &end, 10);
            if (end && *end == '\0' && parsed > 0) return static_cast<std::size_t>(parsed);
        }
        return static_cast<std::size_t>(20000);
    }();
    return value;
}
static std::uint64_t tracked_config_hash(const Config& config) {
    std::string blob = config.content_dir + "\x1f" + config.output_dir + "\x1f" + config.content_ext + "\x1f" + config.output_ext + "\x1f" + config.default_template + "\x1f" + (config.optional_content ? "1" : "0");
    return filesystem::hash_bytes(blob);
}
static bool tracked_entry_cacheable(const TrackedInfo& info) {
    return !info.type_value() && !info.frontmatter_value() && info.content_ext_value().empty() && info.output_ext_value().empty() &&
           !info.minify_value().has_value() && !info.paginate_value().has_value() && info.build_hooks_value().empty() &&
           info.pipeline().depends.empty() && info.pipeline().discovered_hooks.empty();
}
static constexpr char kTrackedCacheMagic[16] = {'N','I','F','T','T','R','K','2','\0','\0','\0','\0','\0','\0','\0','\0'};

constexpr std::uint32_t kTrackedCacheVersionV2 = 2;
constexpr std::uint32_t kTrackedCacheVersionV5 = 5;
constexpr std::uint32_t kTrackedCacheVersionV6 = 6;
constexpr std::size_t kTrackedCacheV2HeaderSize = 64;
constexpr std::size_t kTrackedCacheV3HeaderSize = 128;

struct SourceStamp {
    std::uint64_t size = 0;
    std::int64_t mtime_seconds = 0;
    std::uint32_t mtime_nanoseconds = 0;
    std::int64_t ctime_seconds = 0;
    std::uint32_t ctime_nanoseconds = 0;
    bool valid = false;
};

SourceStamp source_stamp_of(const fs::path& path) {
#ifndef _WIN32
    struct stat st{};
    if (::stat(path.c_str(), &st) != 0 || !S_ISREG(st.st_mode)) return {};
    SourceStamp stamp;
    stamp.size = static_cast<std::uint64_t>(st.st_size);
#ifdef __APPLE__
    stamp.mtime_seconds = static_cast<std::int64_t>(st.st_mtimespec.tv_sec);
    stamp.mtime_nanoseconds = static_cast<std::uint32_t>(st.st_mtimespec.tv_nsec);
    stamp.ctime_seconds = static_cast<std::int64_t>(st.st_ctimespec.tv_sec);
    stamp.ctime_nanoseconds = static_cast<std::uint32_t>(st.st_ctimespec.tv_nsec);
#else
    stamp.mtime_seconds = static_cast<std::int64_t>(st.st_mtim.tv_sec);
    stamp.mtime_nanoseconds = static_cast<std::uint32_t>(st.st_mtim.tv_nsec);
    stamp.ctime_seconds = static_cast<std::int64_t>(st.st_ctim.tv_sec);
    stamp.ctime_nanoseconds = static_cast<std::uint32_t>(st.st_ctim.tv_nsec);
#endif
    stamp.valid = true;
    return stamp;
#else
    (void)path;
    return {};
#endif
}

bool same_source_stamp(const SourceStamp& a, const SourceStamp& b) {
    return a.valid && b.valid && a.size == b.size &&
        a.mtime_seconds == b.mtime_seconds && a.mtime_nanoseconds == b.mtime_nanoseconds &&
        a.ctime_seconds == b.ctime_seconds && a.ctime_nanoseconds == b.ctime_nanoseconds;
}

std::uint64_t tracked_fast_hash(const char* data, std::size_t size);
std::uint64_t tracked_fast_hash_legacy(const char* data, std::size_t size);
constexpr std::uint64_t kSourceDigestChunkSize = 1ull << 20;

std::uint64_t source_digest_combine(const std::vector<std::uint64_t>& hashes) {
    std::uint64_t h = filesystem::kHashBytesSeed;
    for (const std::uint64_t value : hashes)
        h = filesystem::hash_bytes_update(h, &value, sizeof(value));
    return h;
}

std::uint64_t source_digest_from_bytes(const char* data, std::size_t size) {
    const std::size_t chunks = size == 0 ? 0 : (size + kSourceDigestChunkSize - 1) / kSourceDigestChunkSize;
    std::vector<std::uint64_t> hashes(chunks);
    for (std::size_t i = 0; i < chunks; ++i) {
        const std::size_t offset = i * static_cast<std::size_t>(kSourceDigestChunkSize);
        const std::size_t length = std::min<std::size_t>(static_cast<std::size_t>(kSourceDigestChunkSize), size - offset);
        hashes[i] = tracked_fast_hash(data + offset, length);
    }
    return source_digest_combine(hashes);
}

std::uint64_t source_digest_from_file_impl(const fs::path& path, std::uint64_t size, bool legacy) {
#ifndef _WIN32
    if (size > static_cast<std::uint64_t>(std::numeric_limits<off_t>::max())) return 0;
    const std::uint64_t chunks = size == 0 ? 0 : (size + kSourceDigestChunkSize - 1) / kSourceDigestChunkSize;
    if (chunks > (1ull << 24)) return 0;
    int fd;
    do fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    while (fd < 0 && errno == EINTR);
    if (fd < 0) return 0;
    std::vector<std::uint64_t> hashes(static_cast<std::size_t>(chunks));
    auto read_chunk = [&](std::size_t index, char* buffer) -> bool {
        const std::uint64_t offset = static_cast<std::uint64_t>(index) * kSourceDigestChunkSize;
        const std::size_t length = static_cast<std::size_t>(
            std::min<std::uint64_t>(kSourceDigestChunkSize, size - offset));
        std::size_t got = 0;
        while (got < length) {
            const ssize_t n = ::pread(fd, buffer + got, length - got, static_cast<off_t>(offset + got));
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) return false;
            got += static_cast<std::size_t>(n);
        }
        hashes[index] = legacy ? tracked_fast_hash_legacy(buffer, length)
                               : tracked_fast_hash(buffer, length);
        return true;
    };
    bool ok = true;
    const unsigned hardware = std::max(1u, std::thread::hardware_concurrency());
    const std::size_t threads = chunks <= 1 ? 1 : std::min<std::size_t>(
        {static_cast<std::size_t>(hardware), static_cast<std::size_t>(8), static_cast<std::size_t>(chunks)});
    if (threads <= 1) {
        std::vector<char> buffer(static_cast<std::size_t>(std::min<std::uint64_t>(kSourceDigestChunkSize, std::max<std::uint64_t>(size, 1))));
        for (std::size_t i = 0; i < chunks && ok; ++i) ok = read_chunk(i, buffer.data());
    } else {
        std::atomic<std::size_t> next{0};
        std::atomic<bool> failed{false};
        std::vector<std::thread> workers;
        workers.reserve(threads);
        for (std::size_t t = 0; t < threads; ++t) {
            workers.emplace_back([&] {
                std::vector<char> buffer(static_cast<std::size_t>(kSourceDigestChunkSize));
                while (!failed.load(std::memory_order_relaxed)) {
                    const std::size_t index = next.fetch_add(1, std::memory_order_relaxed);
                    if (index >= chunks) break;
                    if (!read_chunk(index, buffer.data())) {
                        failed.store(true, std::memory_order_relaxed);
                        break;
                    }
                }
            });
        }
        for (auto& worker : workers) worker.join();
        ok = !failed.load();
    }
    ::close(fd);
    if (!ok) return 0;
    return source_digest_combine(hashes);
#else
    (void)path; (void)size; (void)legacy; return 0;
#endif
}

std::uint64_t source_digest_from_file(const fs::path& path, std::uint64_t size) {
    return source_digest_from_file_impl(path, size, false);
}
std::uint64_t source_digest_from_file_legacy(const fs::path& path, std::uint64_t size) {
    return source_digest_from_file_impl(path, size, true);
}

namespace {
constexpr std::uint64_t kTrackedValidationRaceWindowNs = 2'000'000'000ull;
constexpr char kTrackedValidationMagic[8] = {'N','I','F','T','V','A','L','1'};
struct TrackedValidationWitness {
    std::uint64_t source_digest = 0;
    std::uint64_t source_size = 0;
    std::int64_t mtime_seconds = 0;
    std::uint32_t mtime_nanoseconds = 0;
    std::int64_t ctime_seconds = 0;
    std::uint32_t ctime_nanoseconds = 0;
    std::uint64_t validated_at_ns = 0;
    bool valid = false;
};
std::uint64_t current_unix_ns() {
    const auto now = std::chrono::system_clock::now().time_since_epoch();
    const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(now).count();
    return ns > 0 ? static_cast<std::uint64_t>(ns) : 0;
}
std::uint64_t stamp_latest_ns(const SourceStamp& stamp) {
    auto to_ns = [](std::int64_t seconds, std::uint32_t nanoseconds) -> std::uint64_t {
        if (seconds < 0) return 0;
        return static_cast<std::uint64_t>(seconds) * 1000000000ull + nanoseconds;
    };
    return std::max(to_ns(stamp.mtime_seconds, stamp.mtime_nanoseconds),
                    to_ns(stamp.ctime_seconds, stamp.ctime_nanoseconds));
}
fs::path tracked_validation_path(const fs::path& root) {
    return root / ".nift/public/tracked-validation.bin";
}
TrackedValidationWitness read_tracked_validation(const fs::path& root) {
    TrackedValidationWitness out;
    auto bytes = filesystem::read_file_checked(tracked_validation_path(root));
    if (!bytes || bytes->size() != 64 || std::memcmp(bytes->data(), kTrackedValidationMagic, 8) != 0) return out;
    const char* p = bytes->data();
    auto get64 = [&](std::size_t at) { std::uint64_t v = 0; std::memcpy(&v, p + at, 8); return v; };
    auto get32 = [&](std::size_t at) { std::uint32_t v = 0; std::memcpy(&v, p + at, 4); return v; };
    auto geti64 = [&](std::size_t at) { std::int64_t v = 0; std::memcpy(&v, p + at, 8); return v; };
    out.source_digest = get64(8);
    out.source_size = get64(16);
    out.mtime_seconds = geti64(24);
    out.mtime_nanoseconds = get32(32);
    out.ctime_seconds = geti64(40);
    out.ctime_nanoseconds = get32(48);
    out.validated_at_ns = get64(56);
    out.valid = true;
    return out;
}
void write_tracked_validation(const fs::path& root, std::uint64_t digest, const SourceStamp& stamp, std::uint64_t validated_at_ns) {
    std::string bytes(64, '\0');
    std::memcpy(bytes.data(), kTrackedValidationMagic, 8);
    auto put64 = [&](std::size_t at, std::uint64_t v) { std::memcpy(bytes.data() + at, &v, 8); };
    auto put32 = [&](std::size_t at, std::uint32_t v) { std::memcpy(bytes.data() + at, &v, 4); };
    auto puti64 = [&](std::size_t at, std::int64_t v) { std::memcpy(bytes.data() + at, &v, 8); };
    put64(8, digest);
    put64(16, stamp.size);
    puti64(24, stamp.mtime_seconds);
    put32(32, stamp.mtime_nanoseconds);
    puti64(40, stamp.ctime_seconds);
    put32(48, stamp.ctime_nanoseconds);
    put64(56, validated_at_ns);
    (void)filesystem::write_file(tracked_validation_path(root), bytes);
}
bool witness_matches(const TrackedValidationWitness& witness, const SourceStamp& stamp, std::uint64_t digest) {
    return witness.valid && witness.source_digest == digest && witness.source_size == stamp.size &&
           witness.mtime_seconds == stamp.mtime_seconds && witness.mtime_nanoseconds == stamp.mtime_nanoseconds &&
           witness.ctime_seconds == stamp.ctime_seconds && witness.ctime_nanoseconds == stamp.ctime_nanoseconds;
}
bool tracked_full_validation_forced() {
    const char* value = std::getenv("NIFT_TRACKED_FULL_VALIDATE");
    return value && *value && std::string(value) != "0";
}
bool tracked_stats_enabled() {
    const char* value = std::getenv("NIFT_TRACKED_STATS");
    return value && *value && std::string(value) != "0";
}
bool tracked_validation_settled(const fs::path& root, const SourceStamp& stamp,
                                 std::uint64_t digest, std::uint64_t cache_generation_ns) {
    const std::uint64_t latest = stamp_latest_ns(stamp);
    if (cache_generation_ns > latest && cache_generation_ns - latest > kTrackedValidationRaceWindowNs)
        return true;
    const auto witness = read_tracked_validation(root);
    return witness_matches(witness, stamp, digest) && witness.validated_at_ns > latest &&
           witness.validated_at_ns - latest > kTrackedValidationRaceWindowNs;
}
} // namespace

std::uint64_t tracked_name_hash(std::string_view value) {
    std::uint64_t h = 1469598103934665603ull;
    for (const unsigned char c : value) { h ^= c; h *= 1099511628211ull; }
    return h;
}

std::uint64_t align8_tracked(std::uint64_t value) { return (value + 7ull) & ~7ull; }

std::uint64_t tracked_record_checksum(std::uint32_t nl, std::uint32_t tl, std::uint32_t template_id,
                                      const char* name, const char* title, std::string_view templ) {
    std::uint64_t h = filesystem::kHashBytesSeed;
    h = filesystem::hash_bytes_update(h, &nl, sizeof(nl));
    h = filesystem::hash_bytes_update(h, &tl, sizeof(tl));
    h = filesystem::hash_bytes_update(h, &template_id, sizeof(template_id));
    if (nl) h = filesystem::hash_bytes_update(h, name, nl);
    if (tl) h = filesystem::hash_bytes_update(h, title, tl);
    const std::uint64_t tlen = templ.size();
    h = filesystem::hash_bytes_update(h, &tlen, sizeof(tlen));
    if (tlen) h = filesystem::hash_bytes_update(h, templ.data(), templ.size());
    return h;
}

// Multi-lane 64-bit hash for large derived-cache payloads/indexes. Four
// independent lanes hide multiply latency and keep full-digest validation
// memory-bandwidth-bound rather than dependency-chain-bound. The full-file v2
// checksum keeps its historical bytewise FNV; V5 derived files use this hash.
std::uint64_t tracked_fast_hash(const char* data, std::size_t size) {
    constexpr std::uint64_t p1 = 11400714785074694791ull;
    constexpr std::uint64_t p2 = 14029467366897019727ull;
    constexpr std::uint64_t p3 = 1609587929392839161ull;
    constexpr std::uint64_t p4 = 9650029242287828579ull;
    constexpr std::uint64_t p5 = 2870177450012600261ull;
    auto rotl = [](std::uint64_t v, unsigned n) { return (v << n) | (v >> (64 - n)); };
    auto read64 = [](const unsigned char* p) {
        std::uint64_t v = 0;
        std::memcpy(&v, p, sizeof(v));
        return v;
    };
    auto round = [&](std::uint64_t acc, std::uint64_t input) {
        return rotl(acc + input * p2, 31) * p1;
    };
    const unsigned char* p = reinterpret_cast<const unsigned char*>(data);
    const unsigned char* const end = p + size;
    std::uint64_t h = filesystem::kHashBytesSeed;
    if (size >= 32) {
        std::uint64_t v1 = h + p1 + p2;
        std::uint64_t v2 = h + p2;
        std::uint64_t v3 = h;
        std::uint64_t v4 = h - p1;
        const unsigned char* const limit = end - 32;
        do {
            v1 = round(v1, read64(p)); p += 8;
            v2 = round(v2, read64(p)); p += 8;
            v3 = round(v3, read64(p)); p += 8;
            v4 = round(v4, read64(p)); p += 8;
        } while (p <= limit);
        h = rotl(v1, 1) + rotl(v2, 7) + rotl(v3, 12) + rotl(v4, 18);
        h = (h ^ round(0, v1)) * p1 + p4;
        h = (h ^ round(0, v2)) * p1 + p4;
        h = (h ^ round(0, v3)) * p1 + p4;
        h = (h ^ round(0, v4)) * p1 + p4;
    } else {
        h += p5;
    }
    h += static_cast<std::uint64_t>(size);
    while (p + 8 <= end) {
        const std::uint64_t k = round(0, read64(p));
        h ^= k;
        h = rotl(h, 27) * p1 + p4;
        p += 8;
    }
    if (p + 4 <= end) {
        std::uint32_t v = 0;
        std::memcpy(&v, p, sizeof(v));
        h ^= static_cast<std::uint64_t>(v) * p1;
        h = rotl(h, 23) * p2 + p3;
        p += 4;
    }
    while (p < end) {
        h ^= static_cast<std::uint64_t>(*p++) * p5;
        h = rotl(h, 11) * p1;
    }
    h ^= h >> 33;
    h *= p2;
    h ^= h >> 29;
    h *= p3;
    h ^= h >> 32;
    return h;
}

// v4.21 V5 derived-cache checksum algorithm, accepted for one-time cache
// upgrade compatibility; new caches are written as V6 with tracked_fast_hash.
std::uint64_t tracked_fast_hash_legacy(const char* data, std::size_t size) {
    std::uint64_t h = filesystem::kHashBytesSeed;
    const unsigned char* p = reinterpret_cast<const unsigned char*>(data);
    while (size >= 8) {
        std::uint64_t word = 0;
        std::memcpy(&word, p, 8);
        h ^= word + 0x9e3779b97f4a7c15ull;
        h *= 0xbf58476d1ce4e5b9ull;
        h = (h << 27) | (h >> 37);
        p += 8; size -= 8;
    }
    while (size--) {
        h ^= static_cast<std::uint64_t>(*p++);
        h *= 0x100000001b3ull;
    }
    return h;
}

// Streaming form of tracked_fast_hash. Produces the exact same value for any
// chunking of the same byte stream and total size; used by the tracked-cache
// writer so its payload checksum agrees with the full-file reader.
struct TrackedFastHasher {
    static constexpr std::uint64_t p1 = 11400714785074694791ull;
    static constexpr std::uint64_t p2 = 14029467366897019727ull;
    static constexpr std::uint64_t p3 = 1609587929392839161ull;
    static constexpr std::uint64_t p4 = 9650029242287828579ull;
    static constexpr std::uint64_t p5 = 2870177450012600261ull;
    static std::uint64_t rotl(std::uint64_t v, unsigned n) { return (v << n) | (v >> (64 - n)); }
    static std::uint64_t round(std::uint64_t acc, std::uint64_t input) {
        return rotl(acc + input * p2, 31) * p1;
    }
    explicit TrackedFastHasher(std::uint64_t size) : total(size), big(size >= 32) {
        const std::uint64_t seed = filesystem::kHashBytesSeed;
        if (big) {
            v1 = seed + p1 + p2; v2 = seed + p2; v3 = seed; v4 = seed - p1;
        } else {
            h = seed + p5;
        }
    }
    void feed(const char* data, std::size_t size) {
        const auto* p = reinterpret_cast<const unsigned char*>(data);
        if (!big) {
            if (size) { std::memcpy(buffer + buffered, p, size); buffered += size; }
            return;
        }
        while (size) {
            const std::size_t take = std::min<std::size_t>(size, 32 - buffered);
            std::memcpy(buffer + buffered, p, take);
            buffered += take; p += take; size -= take;
            if (buffered == 32) {
                auto word = [](const unsigned char* q) { std::uint64_t v = 0; std::memcpy(&v, q, 8); return v; };
                v1 = round(v1, word(buffer)); v2 = round(v2, word(buffer + 8));
                v3 = round(v3, word(buffer + 16)); v4 = round(v4, word(buffer +24));
                buffered = 0;
            }
        }
    }
    std::uint64_t finish() const {
        std::uint64_t out;
        if (big) {
            out = rotl(v1, 1) + rotl(v2, 7) + rotl(v3, 12) + rotl(v4, 18);
            out = (out ^ round(0, v1)) * p1 + p4;
            out = (out ^ round(0, v2)) * p1 + p4;
            out = (out ^ round(0, v3)) * p1 + p4;
            out = (out ^ round(0, v4)) * p1 + p4;
        } else {
            out = h;
        }
        out += total;
        const unsigned char* p = buffer;
        const unsigned char* const end = buffer + buffered;
        while (p + 8 <= end) {
            std::uint64_t word = 0; std::memcpy(&word, p, 8);
            out ^= round(0, word);
            out = rotl(out, 27) * p1 + p4;
            p += 8;
        }
        if (p + 4 <= end) {
            std::uint32_t v = 0; std::memcpy(&v, p, 4);
            out ^= static_cast<std::uint64_t>(v) * p1;
            out = rotl(out, 23) * p2 + p3;
            p += 4;
        }
        while (p < end) {
            out ^= static_cast<std::uint64_t>(*p++) * p5;
            out = rotl(out, 11) * p1;
        }
        out ^= out >> 33; out *= p2;
        out ^= out >> 29; out *= p3;
        out ^= out >> 32;
        return out;
    }
    std::uint64_t total = 0;
    bool big = false;
    std::uint64_t v1 = 0, v2 = 0, v3 = 0, v4 = 0, h = 0;
    unsigned char buffer[32]{};
    std::size_t buffered = 0;
};

std::uint64_t tracked_index_block_checksum(const char* hashes, const char* indices, std::size_t records,
                                           bool legacy = false) {
    const auto hash = [legacy](const char* data, std::size_t size) {
        return legacy ? tracked_fast_hash_legacy(data, size) : tracked_fast_hash(data, size);
    };
    const std::uint64_t h = hash(hashes, records * sizeof(std::uint64_t));
    const std::uint64_t ih = hash(indices, records * sizeof(std::uint32_t));
    return h ^ (ih + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2));
}


static unsigned long long current_process_id_for_temp() {
#ifdef _WIN32
    return static_cast<unsigned long long>(GetCurrentProcessId());
#else
    return static_cast<unsigned long long>(::getpid());
#endif
}

static bool write_tracked_cache(const fs::path& root, std::uint64_t source_size, std::uint64_t source_hash,
                                std::uint64_t config_hash, const std::vector<TrackedInfo>& tracked,
                                const SourceStamp& stamp, std::uint64_t source_digest);

static bool sidecar_cache_all_empty_unchanged(const fs::path& root, const std::vector<TrackedInfo>& tracked,
                                              const Config& config, const std::string& fast_content_dir) {
    auto bytes = filesystem::read_file_checked(root / ".nift/public/sidecar-cache.bin");
    if (!bytes || bytes->size() < 16) return false;
    const std::string& data = *bytes;
    if (data.compare(0, 8, "NIFTS1\0\0", 8) != 0) return false;
    std::size_t pos = 8;
    auto read32 = [&](std::uint32_t& v) -> bool {
        if (pos + 4 > data.size()) return false;
        std::memcpy(&v, data.data() + pos, 4); pos += 4; return true;
    };
    auto read64 = [&](std::uint64_t& v) -> bool {
        if (pos + 8 > data.size()) return false;
        std::memcpy(&v, data.data() + pos, 8); pos += 8; return true;
    };
    std::uint32_t version = 0, count = 0;
    if (!read32(version) || !read32(count) || version != 1) return false;
    struct CachedDir { std::int64_t sec; std::uint32_t nsec; std::uint32_t names; };
    std::unordered_map<std::string_view, CachedDir> cache;
    cache.reserve(count);
    for (std::uint32_t i = 0; i < count; ++i) {
        std::uint32_t path_len = 0;
        if (!read32(path_len) || path_len == 0 || path_len > 65536 || pos + path_len > data.size()) return false;
        const std::string_view parent(data.data() + pos, path_len); pos += path_len;
        std::uint64_t sec = 0; std::uint32_t nsec = 0, names = 0;
        if (!read64(sec) || !read32(nsec) || !read32(names) || names > 10000) return false;
        for (std::uint32_t j = 0; j < names; ++j) {
            std::uint32_t len = 0;
            if (!read32(len) || len == 0 || len > 4096 || pos + len > data.size()) return false;
            pos += len;
        }
        cache.emplace(parent, CachedDir{static_cast<std::int64_t>(sec), nsec, names});
    }
    if (pos != data.size()) return false;
    auto parent_has_sidecar = [](const std::string& full_path) -> bool {
#ifdef _WIN32
        const auto pattern = (fs::path(full_path) / "*.f").native();
        WIN32_FIND_DATAW data;
        const HANDLE handle = FindFirstFileW(pattern.c_str(), &data);
        if (handle == INVALID_HANDLE_VALUE) return true;
        struct CloseFind { HANDLE value; ~CloseFind() { FindClose(value); } } close{handle};
        do {
            const std::string name = fs::path(data.cFileName).generic_string();
            for (const auto suffix : {".build.f", ".pre-build.f", ".post-build.f", "-pre-build.f", "-post-build.f"})
                if (name.size() >= std::char_traits<char>::length(suffix) &&
                    name.compare(name.size() - std::char_traits<char>::length(suffix), std::string::npos, suffix) == 0)
                    return true;
        } while (FindNextFileW(handle, &data));
        return false;
#else
        DIR* dir = ::opendir(full_path.c_str());
        if (!dir) return true;
        bool any = false;
        while (const auto* entry = ::readdir(dir)) {
            const std::string_view name(entry->d_name);
            for (const std::string_view suffix : {".build.f", ".pre-build.f", ".post-build.f", "-pre-build.f", "-post-build.f"})
                if (name.size() >= suffix.size() && name.substr(name.size() - suffix.size()) == suffix) { any = true; break; }
            if (any) break;
        }
        ::closedir(dir);
        return any;
#endif
    };
    auto check_range = [&](std::size_t start, std::size_t stride) -> bool {
        std::string key;
        key.reserve(fast_content_dir.size() + 256);
        std::string full;
        full.reserve(root.native().size() + 256);
        // Many tracked pages can share a content parent (especially with
        // optional-content projects where the content directory does not
        // exist). Verify each distinct parent once per worker instead of
        // stat()/openat()ing the same missing directory for every page.
        std::unordered_map<std::string, bool> parent_checked;
        for (std::size_t i = start; i < tracked.size(); i += stride) {
            const auto& info = tracked[i];
            key.assign(fast_content_dir);
            if (info.name == "/") key += "index";
            else {
                key += info.name;
                if (!info.name.empty() && info.name.back() == '/') key += "index";
            }
            key += info.content_ext_value().empty() ? config.content_ext : info.content_ext_value();
            const std::size_t slash = key.find_last_of('/');
            if (slash == std::string::npos) key.assign(".");
            else key.resize(slash);
            const auto found = cache.find(std::string_view(key));
            // A parent absent from the cache is a newly introduced tracked
            // content directory (for example after a lightweight track
            // mutation). Verify it directly instead of rejecting the whole
            // base cache and reparsing tracked.json.
            CachedDir cached{0, 0, 0};
            if (found != cache.end()) {
                if (found->second.names != 0) return false;
                cached = found->second;
            }
            const auto checked = parent_checked.find(key);
            if (checked != parent_checked.end()) {
                if (checked->second) continue;
                return false;
            }
#ifndef _WIN32
            full.assign(root.native());
            if (!full.empty() && full.back() != '/') full.push_back('/');
            full += key;
            const auto status = filesystem::dependency_status_native(full.c_str());
#else
            const auto status = filesystem::dependency_status(root / fs::path(key));
#endif
            if (!status.exists) {
                const bool absent = !status.error || status.error.value() == ENOENT || status.error.value() == ENOTDIR;
                if (!absent || cached.sec != 0 || cached.nsec != 0) { parent_checked.emplace(key, false); return false; }
                parent_checked.emplace(key, true);
                continue;
            }
            if (status.error || (cached.sec == 0 && cached.nsec == 0) ||
                status.mtime.seconds != cached.sec || status.mtime.nanoseconds != cached.nsec) {
                // A newly created/removed ordinary content file changes its
                // parent directory mtime without adding a build sidecar. Only
                // a directory actually containing a sidecar invalidates the
                // all-empty cache contract.
                if (parent_has_sidecar(full)) { parent_checked.emplace(key, false); return false; }
                parent_checked.emplace(key, true);
                continue;
            }
            parent_checked.emplace(key, true);
        }
        return true;
    };
    const unsigned hardware = std::max(1u, std::thread::hardware_concurrency());
    const std::size_t stride = tracked.size() >= large_project_threshold() ? std::min<std::size_t>(hardware, 8) : 1;
    if (stride == 1) return check_range(0, 1);
    std::atomic<bool> ok{true};
    std::vector<std::thread> workers;
    workers.reserve(stride);
    for (std::size_t t = 0; t < stride; ++t) {
        workers.emplace_back([&, t] {
            if (ok.load(std::memory_order_relaxed) && !check_range(t, stride))
                ok.store(false, std::memory_order_relaxed);
        });
    }
    for (auto& worker : workers) worker.join();
    return ok.load();
}

static bool write_tracked_cache(const fs::path& root, std::uint64_t source_size, std::uint64_t source_hash,
                                std::uint64_t config_hash, const std::vector<TrackedInfo>& tracked,
                                const SourceStamp& stamp, std::uint64_t source_digest) {
    if (tracked.size() < large_project_threshold() || tracked.size() > (1ull << 27)) return false;
    for (const auto& info : tracked) if (!tracked_entry_cacheable(info)) return false;
    std::unordered_map<std::string, std::uint32_t> templates;
    std::vector<std::string_view> template_list;
    std::vector<std::uint32_t> template_ids;
    template_ids.reserve(tracked.size());
    for (const auto& info : tracked) {
        const auto found = templates.find(info.template_path);
        if (found != templates.end()) { template_ids.push_back(found->second); continue; }
        if (template_list.size() >= (1ull << 20)) return false;
        const std::uint32_t id = static_cast<std::uint32_t>(template_list.size());
        templates.emplace(info.template_path, id);
        template_list.emplace_back(info.template_path);
        template_ids.push_back(id);
    }
    const std::uint32_t count = static_cast<std::uint32_t>(tracked.size());
    const std::uint32_t template_count = static_cast<std::uint32_t>(template_list.size());
    std::uint64_t records_size = 0;
    for (std::size_t i = 0; i < tracked.size(); ++i) {
        const auto& info = tracked[i];
        if (info.name.size() > (1u << 20) || info.title.size() > (1u << 22)) return false;
        records_size += 12 + info.name.size() + info.title.size();
    }
    if (records_size >= (1ull << 32)) return false;
    const std::uint64_t payload_start = kTrackedCacheV3HeaderSize;
    const std::uint64_t template_offsets_offset = payload_start;
    const std::uint64_t template_offsets_size = (static_cast<std::uint64_t>(template_count) + 1) * sizeof(std::uint32_t);
    const std::uint64_t template_blob_offset = template_offsets_offset + template_offsets_size;
    std::uint64_t template_blob_size = 0;
    std::vector<std::uint32_t> template_offsets;
    template_offsets.reserve(static_cast<std::size_t>(template_count) + 1);
    for (const auto value : template_list) {
        template_offsets.push_back(static_cast<std::uint32_t>(template_blob_size));
        template_blob_size += value.size();
    }
    if (template_blob_size >= (1ull << 32)) return false;
    template_offsets.push_back(static_cast<std::uint32_t>(template_blob_size));
    const std::uint64_t records_offset = align8_tracked(template_blob_offset + template_blob_size);
    const std::uint64_t record_offsets_offset = align8_tracked(records_offset + records_size);
    const std::uint64_t record_offsets_size = (static_cast<std::uint64_t>(count) + 1) * sizeof(std::uint32_t);
    const std::uint64_t record_checksums_offset = align8_tracked(record_offsets_offset + record_offsets_size);
    const std::uint64_t index_offset = align8_tracked(record_checksums_offset + static_cast<std::uint64_t>(count) * sizeof(std::uint64_t));
    const std::uint64_t index_hashes_size = static_cast<std::uint64_t>(count) * sizeof(std::uint64_t);
    constexpr std::uint32_t kIndexBlockRecords = 64;
    const std::uint64_t index_block_count = (static_cast<std::uint64_t>(count) + kIndexBlockRecords - 1) / kIndexBlockRecords;
    const std::uint64_t index_block_checksums_offset = index_offset + index_hashes_size;
    const std::uint64_t index_block_checksums_size = index_block_count * sizeof(std::uint64_t);
    const std::uint64_t index_indices_offset = index_block_checksums_offset + index_block_checksums_size;
    const std::uint64_t index_indices_size = static_cast<std::uint64_t>(count) * sizeof(std::uint32_t);
    const std::uint64_t total_size = index_indices_offset + index_indices_size;

    std::vector<std::uint32_t> record_offsets;
    std::vector<std::uint64_t> record_checksums;
    record_offsets.reserve(static_cast<std::size_t>(count) + 1);
    record_checksums.reserve(count);
    std::vector<std::pair<std::uint64_t, std::uint32_t>> index_entries;
    index_entries.reserve(count);
    std::uint32_t offset = 0;
    for (std::size_t i = 0; i < tracked.size(); ++i) {
        record_offsets.push_back(offset);
        const auto& info = tracked[i];
        const std::uint32_t nl = static_cast<std::uint32_t>(info.name.size());
        const std::uint32_t tl = static_cast<std::uint32_t>(info.title.size());
        record_checksums.push_back(tracked_record_checksum(nl, tl, template_ids[i],
            info.name.data(), info.title.data(), info.template_path));
        offset += static_cast<std::uint32_t>(12 + info.name.size() + info.title.size());
        index_entries.emplace_back(tracked_name_hash(info.name), static_cast<std::uint32_t>(i));
    }
    record_offsets.push_back(offset);
    std::sort(index_entries.begin(), index_entries.end());

    std::vector<unsigned char> index_hashes_blob;
    std::vector<unsigned char> index_indices_blob;
    index_hashes_blob.reserve(static_cast<std::size_t>(index_hashes_size));
    index_indices_blob.reserve(static_cast<std::size_t>(index_indices_size));
    for (const auto& entry : index_entries) {
        const unsigned char* p = reinterpret_cast<const unsigned char*>(&entry.first);
        index_hashes_blob.insert(index_hashes_blob.end(), p, p + sizeof(entry.first));
    }
    for (const auto& entry : index_entries) {
        const unsigned char* p = reinterpret_cast<const unsigned char*>(&entry.second);
        index_indices_blob.insert(index_indices_blob.end(), p, p + sizeof(entry.second));
    }
    std::vector<std::uint64_t> index_block_checksums(static_cast<std::size_t>(index_block_count));
    for (std::uint64_t block = 0; block < index_block_count; ++block) {
        const std::uint64_t start = block * kIndexBlockRecords;
        const std::uint64_t records = std::min<std::uint64_t>(kIndexBlockRecords, count - start);
        index_block_checksums[static_cast<std::size_t>(block)] = tracked_index_block_checksum(
            reinterpret_cast<const char*>(index_hashes_blob.data()) + start * sizeof(std::uint64_t),
            reinterpret_cast<const char*>(index_indices_blob.data()) + start * sizeof(std::uint32_t),
            static_cast<std::size_t>(records));
    }
    if (source_hash == 0 || source_digest == 0) return false;

    const fs::path dir = root / ".nift/public";
    std::error_code ec; fs::create_directories(dir, ec);
    const fs::path final_path = dir / "tracked-cache.bin";
    static std::atomic<unsigned long long> temp_counter{0};
    const fs::path temp_path = dir / ("tracked-cache.bin.nift-tmp-" + std::to_string(current_process_id_for_temp()) + "-" + std::to_string(temp_counter.fetch_add(1)));
    const std::string temp_native = temp_path.string();
    std::FILE* out = std::fopen(temp_native.c_str(), "wb");
    if (!out) return false;
    std::setvbuf(out, nullptr, _IOFBF, 1 << 20);
    std::array<unsigned char, kTrackedCacheV3HeaderSize> header{};
    auto put32 = [&](std::size_t at, std::uint32_t v) { std::memcpy(header.data() + at, &v, 4); };
    auto put64 = [&](std::size_t at, std::uint64_t v) { std::memcpy(header.data() + at, &v, 8); };
    auto puti64 = [&](std::size_t at, std::int64_t v) { std::memcpy(header.data() + at, &v, 8); };
    std::memcpy(header.data(), kTrackedCacheMagic, 16);
    put32(16, kTrackedCacheVersionV6);
    put32(20, 0);
    put64(24, source_hash);
    put64(32, config_hash);
    put64(40, source_size);
    put32(48, count);
    put32(52, template_count);
    put64(56, 0);
    puti64(64, stamp.mtime_seconds);
    put32(72, stamp.mtime_nanoseconds);
    const std::uint64_t generation_ns = current_unix_ns();
    put32(76, static_cast<std::uint32_t>(generation_ns & 0xffffffffull));
    puti64(80, stamp.ctime_seconds);
    put32(88, stamp.ctime_nanoseconds);
    put32(92, static_cast<std::uint32_t>(generation_ns >> 32));
    put64(96, records_offset);
    put64(104, record_offsets_offset);
    put64(112, index_offset);
    put64(120, source_digest);
    bool ok = std::fwrite(header.data(), 1, header.size(), out) == header.size();
    TrackedFastHasher payload_hasher(total_size - payload_start);
    std::uint64_t payload_cursor = payload_start;
    static constexpr char zero_padding[32] = {};
    auto feed_zeros_to = [&](std::uint64_t target) {
        if (!ok || target < payload_cursor) { ok = false; return; }
        while (payload_cursor < target) {
            const std::size_t chunk = static_cast<std::size_t>(std::min<std::uint64_t>(32, target - payload_cursor));
            payload_hasher.feed(zero_padding, chunk);
            payload_cursor += chunk;
        }
    };
    auto feed_written = [&](const void* data, std::size_t length) {
        if (!ok) return;
        if (length) {
            payload_hasher.feed(static_cast<const char*>(data), length);
            payload_cursor += length;
        }
    };
    auto write_payload_at = [&](std::uint64_t at, const void* data, std::size_t length) -> bool {
        if (!ok || at < payload_start || at < payload_cursor) return false;
        feed_zeros_to(at);
        if (!ok) return false;
        const bool wrote = at == static_cast<std::uint64_t>(std::ftell(out))
            ? (length == 0 || std::fwrite(data, 1, length, out) == length)
            : (std::fseek(out, static_cast<long>(at), SEEK_SET) == 0 &&
               (length == 0 || std::fwrite(data, 1, length, out) == length));
        if (wrote) feed_written(data, length);
        return wrote;
    };
    if (ok) ok = write_payload_at(template_offsets_offset, template_offsets.data(), template_offsets.size() * sizeof(std::uint32_t));
    if (ok) {
        std::uint64_t blob_at = template_blob_offset;
        for (const auto value : template_list) {
            if (!write_payload_at(blob_at, value.data(), value.size())) { ok = false; break; }
            blob_at += value.size();
        }
    }
    if (ok) {
        feed_zeros_to(records_offset);
        if (ok) ok = std::fseek(out, static_cast<long>(records_offset), SEEK_SET) == 0;
    }
    if (ok) {
        for (std::size_t i = 0; i < tracked.size(); ++i) {
            const auto& info = tracked[i];
            const std::uint32_t nl = static_cast<std::uint32_t>(info.name.size());
            const std::uint32_t tl = static_cast<std::uint32_t>(info.title.size());
            const std::uint32_t id = template_ids[i];
            auto put = [&](const void* data, std::size_t length) {
                if (!ok) return;
                if (length && std::fwrite(data, 1, length, out) != length) { ok = false; return; }
                feed_written(data, length);
            };
            put(&nl, 4); put(&tl, 4); put(&id, 4);
            put(info.name.data(), nl);
            put(info.title.data(), tl);
            if (!ok) break;
        }
    }
    if (ok) ok = write_payload_at(record_offsets_offset, record_offsets.data(), record_offsets.size() * sizeof(std::uint32_t));
    if (ok) ok = write_payload_at(record_checksums_offset, record_checksums.data(), record_checksums.size() * sizeof(std::uint64_t));
    if (ok) ok = write_payload_at(index_offset, index_hashes_blob.data(), index_hashes_blob.size());
    if (ok) ok = write_payload_at(index_block_checksums_offset, index_block_checksums.data(), index_block_checksums.size() * sizeof(std::uint64_t));
    if (ok) ok = write_payload_at(index_indices_offset, index_indices_blob.data(), index_indices_blob.size());
    if (ok && total_size > static_cast<std::uint64_t>(std::ftell(out)))
        ok = std::fseek(out, static_cast<long>(total_size - 1), SEEK_SET) == 0 && std::fputc(0, out) != EOF;
    if (ok) feed_zeros_to(total_size);
    if (ok && payload_cursor != total_size) ok = false;
    if (std::fclose(out) != 0) ok = false;
    if (!ok) { fs::remove(temp_path, ec); return false; }
    put64(56, payload_hasher.finish());
    {
        std::FILE* header_out = std::fopen(temp_native.c_str(), "r+b");
        if (!header_out) { fs::remove(temp_path, ec); return false; }
        bool header_ok = std::fwrite(header.data(), 1, header.size(), header_out) == header.size();
        if (std::fclose(header_out) != 0) header_ok = false;
        if (!header_ok) { fs::remove(temp_path, ec); return false; }
    }
    if (!filesystem::replace_file_atomic(temp_path, final_path)) {
        fs::remove(temp_path, ec);
        return false;
    }
    return true;
}


static bool decode_json_string(const char* d, std::size_t end, std::size_t& p, std::string& out);
static bool skip_json_value(const char* d, std::size_t end, std::size_t& p);
namespace {
constexpr std::size_t kTrackIndexHeaderSize = 96;
constexpr char kTrackIndexMagic[16] = {'N','I','F','T','I','D','X','1','\0','\0','\0','\0','\0','\0','\0','\0'};
constexpr std::size_t kTrackIndexCheckpointStride = 64;
struct TrackingIndex {
    std::uint64_t base_source_hash = 0, base_source_size = 0, base_config_hash = 0;
    std::uint32_t base_count = 0, checkpoint_count = 0;
    std::uint64_t checkpoints_offset = 0, array_close = 0;
    std::vector<std::uint64_t> checkpoints;
};
[[maybe_unused]] static bool scan_tracked_json_checkpoints(const fs::path& path, std::uint32_t expected_count,
                                          std::vector<std::uint64_t>& checkpoints,
                                          std::uint64_t& array_close) {
#ifndef _WIN32
    int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    struct stat st{}; if (::fstat(fd, &st) != 0 || st.st_size <= 0) { ::close(fd); return false; }
    const std::size_t size = static_cast<std::size_t>(st.st_size);
    void* map = ::mmap(nullptr, size, PROT_READ, MAP_PRIVATE, fd, 0);
    ::close(fd);
    if (map == MAP_FAILED) return false;
    const char* d = static_cast<const char*>(map);
    auto ws = [&](std::size_t p) { while (p < size && (d[p]==' '||d[p]=='\n'||d[p]=='\r'||d[p]=='\t')) ++p; return p; };
    std::size_t p = ws(0);
    if (p >= size || d[p++] != '{') { ::munmap(map,size); return false; }
    bool found = false;
    while (p < size) {
        p = ws(p); if (p >= size || d[p] == '}') break;
        std::string key;
        if (!decode_json_string(d, size, p, key)) break;
        p = ws(p); if (p >= size || d[p++] != ':') break;
        p = ws(p);
        if (key == "tracked" && p < size && d[p] == '[') { found = true; ++p; break; }
        if (!skip_json_value(d, size, p)) break;
        p = ws(p); if (p < size && d[p] == ',') ++p;
    }
    if (!found) { ::munmap(map,size); return false; }
    checkpoints.clear(); checkpoints.reserve((expected_count + kTrackIndexCheckpointStride - 1) / kTrackIndexCheckpointStride);
    std::uint32_t index = 0;
    while (true) {
        p = ws(p);
        if (p >= size) { ::munmap(map,size); return false; }
        if (d[p] == ']') { array_close = p; break; }
        if (d[p] != '{') { ::munmap(map,size); return false; }
        if (index % kTrackIndexCheckpointStride == 0) checkpoints.push_back(p);
        ++index;
        int depth = 0; bool in_string = false, escaped = false;
        for (; p < size; ++p) {
            char c = d[p];
            if (in_string) { if (escaped) escaped = false; else if (c == '\\') escaped = true; else if (c == '"') in_string = false; continue; }
            if (c == '"') { in_string = true; continue; }
            if (c == '{') ++depth; else if (c == '}') { if (--depth == 0) { ++p; break; } }
        }
        if (depth != 0) { ::munmap(map,size); return false; }
        p = ws(p);
        if (p < size && d[p] == ',') { ++p; continue; }
        if (p < size && d[p] == ']') { array_close = p; break; }
        ::munmap(map,size); return false;
    }
    ::munmap(map, size);
    return index == expected_count;
#else
    (void)path; (void)expected_count; (void)checkpoints; (void)array_close; return false;
#endif
}
static bool try_load_tracking_index(const fs::path& root, const Config& config, TrackingIndex& out) {
    auto bytes = filesystem::read_file_checked(root / ".nift/public/tracking-index.bin");
    if (!bytes || bytes->size() < kTrackIndexHeaderSize) return false;
    const char* p = bytes->data();
    if (std::memcmp(p, kTrackIndexMagic, 16) != 0) return false;
    auto g32 = [&](std::size_t at) { std::uint32_t v = 0; std::memcpy(&v, p + at, 4); return v; };
    auto g64 = [&](std::size_t at) { std::uint64_t v = 0; std::memcpy(&v, p + at, 8); return v; };
    if (g32(16) != 1) return false;
    out.base_source_hash = g64(24); out.base_source_size = g64(32); out.base_config_hash = g64(40);
    out.base_count = g32(48); out.checkpoint_count = g32(52);
    out.checkpoints_offset = g64(56); out.array_close = g64(64);
    const std::uint64_t hash = g64(72);
    if (out.base_config_hash != tracked_config_hash(config)) return false;
    if (out.checkpoint_count != (out.base_count + kTrackIndexCheckpointStride - 1) / kTrackIndexCheckpointStride) return false;
    const std::size_t payload_size = static_cast<std::size_t>(out.checkpoint_count) * sizeof(std::uint64_t);
    if (out.checkpoints_offset != kTrackIndexHeaderSize || bytes->size() != kTrackIndexHeaderSize + payload_size) return false;
    if (filesystem::hash_bytes(std::string(bytes->data() + kTrackIndexHeaderSize, payload_size)) != hash) return false;
    out.checkpoints.resize(out.checkpoint_count);
    if (payload_size) std::memcpy(out.checkpoints.data(), p + kTrackIndexHeaderSize, payload_size);
    return true;
}
// Prefer a bounded header pread: large tracked caches are hundreds of MB and
// tracking availability/mutation checks only need the fixed header fields.
static bool read_tracked_cache_header_prefix(const fs::path& root, char out[128]) {
#ifndef _WIN32
    const fs::path path = root / ".nift/public/tracked-cache.bin";
    int fd;
    do fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    while (fd < 0 && errno == EINTR);
    if (fd < 0) return false;
    std::size_t got = 0;
    while (got < 128) {
        const ssize_t n = ::pread(fd, out + got, 128 - got, static_cast<off_t>(got));
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) { ::close(fd); return false; }
        got += static_cast<std::size_t>(n);
    }
    ::close(fd);
    return true;
#else
    auto bytes = filesystem::read_file_checked(root / ".nift/public/tracked-cache.bin");
    if (!bytes || bytes->size() < 128) return false;
    std::memcpy(out, bytes->data(), 128);
    return true;
#endif
}
[[maybe_unused]] static bool read_tracked_cache_identity(const fs::path& root, const Config& config, TrackingIndex& out) {
    char prefix[128];
    if (!read_tracked_cache_header_prefix(root, prefix)) return false;
    if (std::memcmp(prefix, kTrackedCacheMagic, 16) != 0) return false;
    const char* p = prefix;
    auto g32 = [&](std::size_t at) { std::uint32_t v = 0; std::memcpy(&v, p + at, 4); return v; };
    auto g64 = [&](std::size_t at) { std::uint64_t v = 0; std::memcpy(&v, p + at, 8); return v; };
    if ((g32(16) != kTrackedCacheVersionV5 && g32(16) != kTrackedCacheVersionV6) || g64(32) != tracked_config_hash(config)) return false;
    out.base_source_hash = g64(24); out.base_source_size = g64(40); out.base_count = g32(48);
    return out.base_source_hash != 0 && out.base_count >= large_project_threshold();
}
static bool ensure_tracking_index(const fs::path& root, const Config& config,
                                  const std::vector<TrackedInfo>& tracked) {
#ifndef _WIN32
    TrackingIndex identity;
    if (!read_tracked_cache_identity(root, config, identity)) return false;
    if (identity.base_count != tracked.size()) return false;
    TrackingIndex existing;
    if (try_load_tracking_index(root, config, existing) &&
        existing.base_source_hash == identity.base_source_hash &&
        existing.base_source_size == identity.base_source_size &&
        existing.base_count == identity.base_count) return true;
    std::vector<std::uint64_t> checkpoints; std::uint64_t array_close = 0;
    if (!scan_tracked_json_checkpoints(root / ".nift/tracked.json", identity.base_count, checkpoints, array_close)) return false;
    std::string payload(reinterpret_cast<const char*>(checkpoints.data()), checkpoints.size() * sizeof(std::uint64_t));
    const std::uint64_t hash = filesystem::hash_bytes(payload);
    std::string out(kTrackIndexHeaderSize, '\0');
    std::memcpy(out.data(), kTrackIndexMagic, 16);
    auto p32 = [&](std::size_t at, std::uint32_t v) { std::memcpy(out.data() + at, &v, 4); };
    auto p64 = [&](std::size_t at, std::uint64_t v) { std::memcpy(out.data() + at, &v, 8); };
    p32(16, 1); p64(24, identity.base_source_hash); p64(32, identity.base_source_size);
    p64(40, tracked_config_hash(config)); p32(48, identity.base_count);
    p32(52, static_cast<std::uint32_t>(checkpoints.size()));
    p64(56, kTrackIndexHeaderSize); p64(64, array_close); p64(72, hash);
    out += payload;
    const fs::path final_path = root / ".nift/public/tracking-index.bin";
    static std::atomic<unsigned long long> index_temp_counter{0};
    const fs::path temp_path = root / (".nift/public/tracking-index.bin.nift-tmp-" +
        std::to_string(current_process_id_for_temp()) + "-" +
        std::to_string(index_temp_counter.fetch_add(1, std::memory_order_relaxed)));
    if (!filesystem::write_file(temp_path, out)) return false;
    if (!filesystem::replace_file_atomic(temp_path, final_path)) {
        std::error_code ec; fs::remove(temp_path, ec);
        return false;
    }
    return true;
#else
    (void)root; (void)config; (void)tracked; return false;
#endif
}
} // namespace

[[maybe_unused]] static bool try_load_tracked_cache(const fs::path& root, const Config& config, std::vector<TrackedInfo>& tracked,
                                   std::uint64_t source_hash, std::uint64_t config_hash, std::uint64_t source_size,
                                   const std::string& fast_content_dir, std::uint32_t* loaded_version = nullptr,
                                   const fs::path* digest_source_path = nullptr,
                                   const SourceStamp* expected_stamp = nullptr) {
    auto bytes = filesystem::read_file_checked(root / ".nift/public/tracked-cache.bin");
    if (!bytes || bytes->size() < kTrackedCacheV2HeaderSize) return false;
    const std::string& data = *bytes;
    if (std::memcmp(data.data(), kTrackedCacheMagic, 16) != 0) return false;
    std::uint32_t version=0, reserved=0, count=0, template_count=0;
    std::uint64_t stored_source_hash=0, stored_config_hash=0, stored_size=0, stored_checksum=0;
    std::memcpy(&version, data.data()+16, 4); std::memcpy(&reserved, data.data()+20, 4);
    std::memcpy(&stored_source_hash, data.data()+24, 8); std::memcpy(&stored_config_hash, data.data()+32, 8);
    std::memcpy(&stored_size, data.data()+40, 8); std::memcpy(&count, data.data()+48, 4); std::memcpy(&template_count, data.data()+52, 4);
    std::memcpy(&stored_checksum, data.data()+56, 8);
    if ((version != kTrackedCacheVersionV2 && version != kTrackedCacheVersionV5 &&
         version != kTrackedCacheVersionV6) ||
        stored_config_hash != config_hash ||
        stored_size != source_size || count < large_project_threshold() || count > (1u << 27) || template_count > (1u << 20)) return false;
    const bool legacy_v5 = version == kTrackedCacheVersionV5;
    const SourceStamp cache_stamp = expected_stamp ? *expected_stamp
        : digest_source_path ? source_stamp_of(*digest_source_path)
                             : source_stamp_of(root / ".nift/tracked.json");
    std::uint64_t stored_source_digest = 0;
    std::uint64_t cache_generation_ns = 0;
    if (version == kTrackedCacheVersionV5 || version == kTrackedCacheVersionV6) {
        if (data.size() < kTrackedCacheV3HeaderSize) return false;
        std::memcpy(&stored_source_digest, data.data() + 120, 8);
        if (stored_source_digest == 0) return false;
        const std::int64_t header_mtime_seconds = [&] {
            std::int64_t v = 0; std::memcpy(&v, data.data() + 64, 8); return v;
        }();
        std::uint32_t header_mtime_ns = 0, header_ctime_ns = 0;
        std::memcpy(&header_mtime_ns, data.data() + 72, 4);
        const std::int64_t header_ctime_seconds = [&] {
            std::int64_t v = 0; std::memcpy(&v, data.data() + 80, 8); return v;
        }();
        std::memcpy(&header_ctime_ns, data.data() + 88, 4);
        if (!cache_stamp.valid || header_mtime_seconds != cache_stamp.mtime_seconds ||
            header_mtime_ns != cache_stamp.mtime_nanoseconds ||
            header_ctime_seconds != cache_stamp.ctime_seconds ||
            header_ctime_ns != cache_stamp.ctime_nanoseconds) {
            if (tracked_stats_enabled())
                std::fprintf(stderr, "NIFT_TRACKED_STATS validation=full-digest-mismatch\n");
            return false;
        }
        std::uint32_t generation_low = 0, generation_high = 0;
        std::memcpy(&generation_low, data.data() + 76, 4);
        std::memcpy(&generation_high, data.data() + 92, 4);
        cache_generation_ns =
            (static_cast<std::uint64_t>(generation_high) << 32) | generation_low;
        const std::uint64_t now_sanity = current_unix_ns();
        if (cache_generation_ns > now_sanity + 86400000000000ull) return false;
    }
    if (source_hash == 0 && digest_source_path) {
        if ((version != kTrackedCacheVersionV5 && version != kTrackedCacheVersionV6) ||
            stored_source_digest == 0) return false;
        const SourceStamp current_stamp = cache_stamp;
        const bool stats_enabled = [] {
            const char* value = std::getenv("NIFT_TRACKED_STATS");
            return value && *value && std::string(value) != "0";
        }();
        const bool force_full_validation = tracked_full_validation_forced();
        if (!force_full_validation && current_stamp.valid &&
            tracked_validation_settled(root, current_stamp, stored_source_digest, cache_generation_ns)) {
            if (stats_enabled) std::fprintf(stderr, "NIFT_TRACKED_STATS validation=metadata-fast-path\n");
        } else {
            const std::uint64_t actual_digest = legacy_v5
                ? source_digest_from_file_legacy(*digest_source_path, source_size)
                : source_digest_from_file(*digest_source_path, source_size);
            if (actual_digest == 0 || actual_digest != stored_source_digest) {
                if (stats_enabled) std::fprintf(stderr, "NIFT_TRACKED_STATS validation=full-digest-mismatch\n");
                return false;
            }
            if (current_stamp.valid) {
                const std::uint64_t now_ns = current_unix_ns();
                const std::uint64_t latest_ns = stamp_latest_ns(current_stamp);
                if (now_ns > latest_ns && now_ns - latest_ns > kTrackedValidationRaceWindowNs)
                    write_tracked_validation(root, stored_source_digest, current_stamp, now_ns);
            }
            if (stats_enabled) std::fprintf(stderr, "NIFT_TRACKED_STATS validation=full-digest\n");
        }
    } else if (stored_source_hash != source_hash) return false;
    const std::size_t payload_start = (version == kTrackedCacheVersionV5 || version == kTrackedCacheVersionV6) ? kTrackedCacheV3HeaderSize : kTrackedCacheV2HeaderSize;
    if (data.size() < payload_start) return false;
    const std::uint64_t actual_checksum = version == kTrackedCacheVersionV6
        ? tracked_fast_hash(data.data() + payload_start, data.size() - payload_start)
        : version == kTrackedCacheVersionV5
            ? tracked_fast_hash_legacy(data.data() + payload_start, data.size() - payload_start)
            : filesystem::hash_bytes_update(filesystem::kHashBytesSeed,
                data.data() + payload_start, data.size() - payload_start);
    if (stored_checksum != actual_checksum) return false;
    std::size_t pos = payload_start;
    std::vector<std::string_view> templates;
    templates.reserve(template_count);
    std::uint64_t records_offset = payload_start;
    std::uint64_t record_offsets_offset = 0;
    std::uint64_t index_offset = 0;
    if (version == kTrackedCacheVersionV2) {
        for (std::uint32_t i = 0; i < template_count; ++i) {
            std::uint32_t length = 0;
            if (pos + 4 > data.size()) return false;
            std::memcpy(&length, data.data()+pos, 4); pos += 4;
            if (length > (1u << 20) || pos + static_cast<std::size_t>(length) > data.size()) return false;
            templates.emplace_back(data.data()+pos, length);
            pos += length;
        }
        records_offset = pos;
    } else {
        std::memcpy(&records_offset, data.data()+96, 8);
        std::memcpy(&record_offsets_offset, data.data()+104, 8);
        std::memcpy(&index_offset, data.data()+112, 8);
        const std::uint64_t record_offsets_size = (static_cast<std::uint64_t>(count) + 1) * sizeof(std::uint32_t);
        const std::uint64_t data_size = data.size();
        if (record_offsets_offset - records_offset > std::numeric_limits<std::uint32_t>::max()) return false;
        auto fits = [&](std::uint64_t offset, std::uint64_t length) {
            return offset <= data_size && length <= data_size - offset;
        };
        if (!fits(record_offsets_offset, record_offsets_size) ||
            records_offset > record_offsets_offset || record_offsets_offset > index_offset ||
            index_offset > data_size) return false;
        const std::uint64_t record_offsets_end = record_offsets_offset + record_offsets_size;
        if (record_offsets_end > std::numeric_limits<std::uint64_t>::max() - 7) return false;
        const std::uint64_t record_checksums_offset = align8_tracked(record_offsets_end);
        const std::uint64_t checksums_size = static_cast<std::uint64_t>(count) * sizeof(std::uint64_t);
        if (!fits(record_checksums_offset, checksums_size) ||
            record_checksums_offset + checksums_size > index_offset) return false;
        const std::uint64_t template_offsets_offset = payload_start;
        const std::uint64_t template_offsets_size = (static_cast<std::uint64_t>(template_count) + 1) * sizeof(std::uint32_t);
        if (template_offsets_offset > records_offset || template_offsets_size > records_offset - template_offsets_offset) return false;
        const std::uint64_t template_blob_offset = template_offsets_offset + template_offsets_size;
        if (template_blob_offset > records_offset) return false;
        std::vector<std::uint32_t> offsets(template_count + 1);
        std::memcpy(offsets.data(), data.data() + template_offsets_offset, offsets.size() * sizeof(std::uint32_t));
        const std::uint64_t blob_size = records_offset - template_blob_offset;
        if (offsets[0] != 0) return false;
        for (std::uint32_t i = 0; i < template_count; ++i) {
            if (offsets[i] > offsets[i + 1] || offsets[i + 1] > blob_size) return false;
            templates.emplace_back(data.data() + template_blob_offset + offsets[i], offsets[i + 1] - offsets[i]);
        }
        pos = static_cast<std::size_t>(records_offset);
    }
    std::vector<TrackedInfo> loaded; loaded.reserve(count);
    std::uint32_t running_offset = 0;
    for (std::uint32_t i = 0; i < count; ++i) {
        if (version == kTrackedCacheVersionV5 || version == kTrackedCacheVersionV6) {
            const std::size_t offsets_begin = static_cast<std::size_t>(record_offsets_offset);
            if (offsets_begin + static_cast<std::size_t>(i + 1) * sizeof(std::uint32_t) > data.size()) return false;
            std::uint32_t stored = 0;
            std::memcpy(&stored, data.data() + offsets_begin + static_cast<std::size_t>(i) * sizeof(std::uint32_t), 4);
            if (stored != running_offset) return false;
        }
        std::uint32_t nl=0, tl=0, template_id=0;
        if (pos + 12 > data.size()) return false;
        std::memcpy(&nl, data.data()+pos, 4); std::memcpy(&tl, data.data()+pos+4, 4);
        std::memcpy(&template_id, data.data()+pos+8, 4); pos += 12;
        if (nl == 0 || nl > (1u << 20) || tl > (1u << 22) || template_id >= template_count) return false;
        if (static_cast<std::size_t>(nl) + tl > data.size() - pos) return false;
        if ((version == kTrackedCacheVersionV5 || version == kTrackedCacheVersionV6) && pos + static_cast<std::size_t>(nl) + tl > record_offsets_offset) return false;
        TrackedInfo info{std::string(data.data()+pos, nl), std::string(data.data()+pos+nl, tl),
                         std::string(templates[template_id]), {}};
        pos += static_cast<std::size_t>(nl) + tl;
        running_offset += 12 + nl + tl;
        loaded.emplace_back(std::move(info));
    }
    if (version == kTrackedCacheVersionV5 || version == kTrackedCacheVersionV6) {
        if (pos > record_offsets_offset || record_offsets_offset - pos >= 8) return false;
        if (static_cast<std::uint64_t>(pos - records_offset) != running_offset) return false;
        const std::size_t offsets_begin = static_cast<std::size_t>(record_offsets_offset);
        if (offsets_begin + (static_cast<std::size_t>(count) + 1) * sizeof(std::uint32_t) > data.size()) return false;
        std::uint32_t last = 0;
        std::memcpy(&last, data.data() + offsets_begin + static_cast<std::size_t>(count) * sizeof(std::uint32_t), 4);
        if (last != running_offset) return false;
        const std::uint64_t index_hashes_size = static_cast<std::uint64_t>(count) * sizeof(std::uint64_t);
        const std::uint64_t index_block_count = (static_cast<std::uint64_t>(count) + 63) / 64;
        const std::uint64_t index_block_checksums_size = index_block_count * sizeof(std::uint64_t);
        const std::uint64_t index_indices_size = static_cast<std::uint64_t>(count) * sizeof(std::uint32_t);
        const std::uint64_t index_bytes = index_hashes_size + index_block_checksums_size + index_indices_size;
        if (index_offset > data.size() || index_bytes != data.size() - index_offset) return false;
    } else if (pos != data.size()) return false;
    if (!sidecar_cache_all_empty_unchanged(root, loaded, config, fast_content_dir)) return false;
    tracked = std::move(loaded);
    if (loaded_version) *loaded_version = version;
    return true;
}

[[maybe_unused]] static bool split_simple_tracked_elements(std::string_view src, std::vector<std::string_view>& out) {
    std::size_t p = 0;
    auto ws = [&]() { while (p < src.size() && (src[p] == ' ' || src[p] == '\n' || src[p] == '\r' || src[p] == '\t')) ++p; };
    ws(); if (p >= src.size() || src[p] != '{') return false; ++p;
    ws(); if (src.substr(p, 9) != "\"tracked\"") return false; p += 9;
    ws(); if (p >= src.size() || src[p] != ':') return false; ++p;
    ws(); if (p >= src.size() || src[p] != '[') return false; ++p;
    ws(); if (p < src.size() && src[p] == ']') { ++p; ws(); if (p < src.size() && src[p] == '}') ++p; ws(); return p == src.size(); }
    while (true) {
        ws(); if (p >= src.size() || src[p] != '{') return false;
        const std::size_t start = p;
        int depth = 0; bool in_string = false; bool escaped = false;
        for (; p < src.size(); ++p) {
            const char c = src[p];
            if (in_string) { if (escaped) escaped = false; else if (c == '\\') escaped = true; else if (c == '"') in_string = false; continue; }
            if (c == '"') { in_string = true; continue; }
            if (c == '{') ++depth;
            else if (c == '}') { --depth; if (depth == 0) { ++p; break; } }
        }
        if (depth != 0) return false;
        out.emplace_back(src.substr(start, p - start));
        ws();
        if (p < src.size() && src[p] == ',') { ++p; continue; }
        if (p < src.size() && src[p] == ']') { ++p; break; }
        return false;
    }
    ws(); if (p >= src.size() || src[p] != '}') return false; ++p;
    ws(); return p == src.size();
}
}


namespace {
constexpr std::size_t kOverlayHeaderSize = 144;
constexpr char kOverlayMagic[16] = {'N','I','F','T','T','R','K','O','V','2','\0','\0','\0','\0','\0','\0'};
constexpr std::uint32_t kOverlayVersionLegacy = 2;
constexpr std::uint32_t kOverlayVersion = 3;
constexpr std::size_t kOverlayOpHeaderSize = 32;
[[maybe_unused]] static std::uint32_t max_overlay_ops() {
    static const std::uint32_t value = [] {
        const char* setting = std::getenv("NIFT_TRACKING_OVERLAY_MAX_OPS");
        if (setting && *setting) {
            char* end = nullptr;
            const unsigned long parsed = std::strtoul(setting, &end, 10);
            if (end && *end == '\0' && parsed >= 8 && parsed <= 1000000) return static_cast<std::uint32_t>(parsed);
        }
        return static_cast<std::uint32_t>(2048);
    }();
    return value;
}
[[maybe_unused]] static std::size_t max_overlay_bytes() {
    static const std::size_t value = [] {
        const char* setting = std::getenv("NIFT_TRACKING_OVERLAY_MAX_BYTES");
        if (setting && *setting) {
            char* end = nullptr;
            const unsigned long long parsed = std::strtoull(setting, &end, 10);
            if (end && *end == '\0' && parsed >= 4096 && parsed <= (1ull << 30)) return static_cast<std::size_t>(parsed);
        }
        return static_cast<std::size_t>(4u << 20);
    }();
    return value;
}
constexpr char kWalMagic[16] = {'N','I','F','T','W','A','L','1','\0','\0','\0','\0','\0','\0','\0','\0'};
constexpr std::size_t kWalHeaderSize = 48;
struct OverlayHeader {
    std::uint32_t version = kOverlayVersion;
    std::uint64_t base_source_hash = 0, base_source_size = 0;
    std::uint64_t array_close = 0;
    std::uint32_t base_count = 0, final_count = 0, op_count = 0;
    std::uint64_t base_mtime_sec = 0, base_ctime_sec = 0;
    std::uint32_t base_mtime_ns = 0, base_ctime_ns = 0;
    std::uint64_t head_size = 0;
    std::int64_t head_mtime_sec = 0, head_ctime_sec = 0;
    std::uint32_t head_mtime_ns = 0, head_ctime_ns = 0;
    std::uint64_t payload_size = 0, payload_hash = 0;
};
struct OverlayOp {
    std::uint8_t kind = 0; // 1 add, 2 remove
    std::uint64_t json_start = 0;
    std::uint32_t json_len = 0;
    TrackedInfo info;
};
struct OverlayState {
    bool exists = false;
    OverlayHeader header;
    std::vector<OverlayOp> ops;
    std::string payload;
    std::unordered_map<std::string_view, OverlayOp*> added_final;
    std::unordered_set<std::string_view> base_suppressed;
    std::vector<OverlayOp*> add_order;
};
static void put32(std::string& out, std::size_t at, std::uint32_t v) { std::memcpy(out.data() + at, &v, 4); }
static void put64(std::string& out, std::size_t at, std::uint64_t v) { std::memcpy(out.data() + at, &v, 8); }
static std::uint32_t get32(const char* p, std::size_t at) { std::uint32_t v=0; std::memcpy(&v,p+at,4); return v; }
static std::uint64_t get64(const char* p, std::size_t at) { std::uint64_t v=0; std::memcpy(&v,p+at,8); return v; }
static constexpr char kCacheMagic[16] = {'N','I','F','T','T','R','K','2','\0','\0','\0','\0','\0','\0','\0','\0'};

static bool read_base_cache_header(const fs::path& root, const Config& config, const SourceStamp& stamp,
                                   std::uint64_t file_size, OverlayHeader& h) {
    char prefix[128];
    if (!read_tracked_cache_header_prefix(root, prefix)) return false;
    const char* b = prefix;
    if (std::memcmp(b, kCacheMagic, 16) != 0 ||
        (get32(b, 16) != kTrackedCacheVersionV5 && get32(b, 16) != kTrackedCacheVersionV6)) return false;
    h.base_source_hash = get64(b, 24);
    if (get64(b, 32) != tracked_config_hash(config) || get64(b, 40) != file_size) return false;
    h.base_source_size = file_size;
    h.base_count = get32(b, 48);
    h.base_mtime_sec = get64(b, 64);
    h.base_mtime_ns = get32(b, 72);
    h.base_ctime_sec = get64(b, 80);
    h.base_ctime_ns = get32(b, 88);
    return h.base_source_hash != 0 && h.base_count >= large_project_threshold() &&
        h.base_mtime_sec == static_cast<std::uint64_t>(stamp.mtime_seconds) &&
        h.base_mtime_ns == stamp.mtime_nanoseconds &&
        h.base_ctime_sec == static_cast<std::uint64_t>(stamp.ctime_seconds) &&
        h.base_ctime_ns == stamp.ctime_nanoseconds;
}
[[maybe_unused]] static void put_header(std::string& out, const OverlayHeader& h) {
    out.assign(kOverlayHeaderSize, '\0');
    std::memcpy(out.data(), kOverlayMagic, 16);
    put32(out, 16, h.version); put32(out, 20, 0);
    put64(out, 24, h.base_source_hash); put64(out, 32, h.base_source_size);
    put32(out, 40, h.base_count); put32(out, 44, h.final_count); put32(out, 48, h.op_count);
    put32(out, 52, static_cast<std::uint32_t>(h.array_close & 0xffffffffu));
    put64(out, 56, h.head_size); put64(out, 64, static_cast<std::uint64_t>(h.head_mtime_sec));
    put32(out, 72, h.head_mtime_ns); put32(out, 76, 0);
    put64(out, 80, static_cast<std::uint64_t>(h.head_ctime_sec)); put32(out, 88, h.head_ctime_ns);
    put32(out, 92, static_cast<std::uint32_t>(h.array_close >> 32));
    put64(out, 96, h.base_mtime_sec); put32(out, 104, h.base_mtime_ns); put32(out, 108, 0);
    put64(out, 112, h.base_ctime_sec); put32(out, 120, h.base_ctime_ns); put32(out, 124, 0);
    put64(out, 128, h.payload_size); put64(out, 136, h.payload_hash);
}
static std::uint64_t overlay_payload_hash(std::uint32_t version, std::uint64_t array_close,
                                           std::string_view payload) {
    if (version == kOverlayVersion) {
        std::uint64_t hash = filesystem::hash_bytes_update(filesystem::kHashBytesSeed,
                                                           &array_close, sizeof(array_close));
        return filesystem::hash_bytes_update(hash, payload.data(), payload.size());
    }
    return filesystem::hash_bytes(std::string(payload));
}
static bool parse_overlay_header(const std::string& file, OverlayHeader& h, std::string_view& payload) {
    if (file.size() < kOverlayHeaderSize) return false;
    const char* p = file.data();
    if (std::memcmp(p, kOverlayMagic, 16) != 0) return false;
    const std::uint32_t version = get32(p, 16);
    if (version != kOverlayVersionLegacy && version != kOverlayVersion) return false;
    h.version = version;
    h.base_source_hash = get64(p, 24); h.base_source_size = get64(p, 32);
    h.base_count = get32(p, 40); h.final_count = get32(p, 44); h.op_count = get32(p, 48);
    h.head_size = get64(p, 56);
    h.head_mtime_sec = static_cast<std::int64_t>(get64(p, 64)); h.head_mtime_ns = get32(p, 72);
    h.head_ctime_sec = static_cast<std::int64_t>(get64(p, 80)); h.head_ctime_ns = get32(p, 88);
    h.array_close = version == kOverlayVersion
        ? (static_cast<std::uint64_t>(get32(p, 52)) |
           (static_cast<std::uint64_t>(get32(p, 92)) << 32))
        : 0;
    h.base_mtime_sec = get64(p, 96); h.base_mtime_ns = get32(p, 104);
    h.base_ctime_sec = get64(p, 112); h.base_ctime_ns = get32(p, 120);
    h.payload_size = get64(p, 128); h.payload_hash = get64(p, 136);
    if (h.payload_size != file.size() - kOverlayHeaderSize) return false;
    payload = std::string_view(file.data() + kOverlayHeaderSize, static_cast<std::size_t>(h.payload_size));
    return overlay_payload_hash(version, h.array_close, payload) == h.payload_hash;
}
static bool head_stamp_matches(const OverlayHeader& h, const SourceStamp& stamp) {
    return stamp.valid && !(stamp.mtime_nanoseconds == 0 && stamp.ctime_nanoseconds == 0) &&
        h.head_size == stamp.size &&
        h.head_mtime_sec == stamp.mtime_seconds && h.head_mtime_ns == stamp.mtime_nanoseconds &&
        h.head_ctime_sec == stamp.ctime_seconds && h.head_ctime_ns == stamp.ctime_nanoseconds;
}
[[maybe_unused]] static void append_op(std::string& payload, std::uint8_t kind, std::uint64_t json_start,
                      std::uint32_t json_len, const TrackedInfo& info) {
    const std::size_t at = payload.size();
    payload.resize(at + kOverlayOpHeaderSize);
    std::uint32_t kind_word = kind, nl = static_cast<std::uint32_t>(info.name.size());
    std::uint32_t tl = kind == 1 ? static_cast<std::uint32_t>(info.title.size()) : 0;
    std::uint32_t pl = kind == 1 ? static_cast<std::uint32_t>(info.template_path.size()) : 0;
    std::memcpy(payload.data() + at, &kind_word, 4);
    std::memcpy(payload.data() + at + 8, &json_start, 8);
    std::memcpy(payload.data() + at + 16, &json_len, 4);
    std::memcpy(payload.data() + at + 20, &nl, 4);
    std::memcpy(payload.data() + at + 24, &tl, 4);
    std::memcpy(payload.data() + at + 28, &pl, 4);
    payload.append(info.name);
    if (tl) payload.append(info.title.data(), tl);
    if (pl) payload.append(info.template_path.data(), pl);
}
static bool parse_overlay_ops(std::string_view payload, std::uint32_t expected_ops, OverlayState& st) {
    st.ops.clear(); st.added_final.clear(); st.base_suppressed.clear(); st.add_order.clear();
    st.ops.reserve(expected_ops);
    const char* p = payload.data(); const char* end = p + payload.size();
    std::uint32_t count = 0;
    while (p < end) {
        if (end - p < static_cast<std::ptrdiff_t>(kOverlayOpHeaderSize)) return false;
        std::uint32_t kind = 0, jl = 0, nl = 0, tl = 0, pl = 0; std::uint64_t js = 0;
        std::memcpy(&kind,p,4); std::memcpy(&js,p+8,8); std::memcpy(&jl,p+16,4);
        std::memcpy(&nl,p+20,4); std::memcpy(&tl,p+24,4); std::memcpy(&pl,p+28,4);
        p += kOverlayOpHeaderSize;
        if ((kind != 1 && kind != 2) || nl == 0 || nl > (1u<<20) || tl > (1u<<22) || pl > (1u<<20)) return false;
        if (static_cast<std::size_t>(end - p) < static_cast<std::size_t>(nl) + tl + pl) return false;
        OverlayOp op; op.kind = static_cast<std::uint8_t>(kind); op.json_start = js; op.json_len = jl;
        op.info.name.assign(p, nl); p += nl;
        if (tl) { op.info.title.assign(p, tl); p += tl; }
        if (pl) { op.info.template_path.assign(p, pl); p += pl; }
        if (kind == 1) {
            if (!valid_tracked_name(op.info.name) || !simple_tracked_name(op.info.name) ||
                !simple_relative_string(op.info.template_path)) return false;
        }
        st.ops.push_back(std::move(op));
        ++count;
    }
    if (p != end || count != expected_ops) return false;
    st.added_final.reserve(expected_ops);
    for (auto& op : st.ops) {
        const std::string_view op_name(op.info.name);
        if (op.kind == 2) {
            auto it = st.added_final.find(op_name);
            if (it != st.added_final.end()) st.added_final.erase(it);
            else st.base_suppressed.insert(op_name);
        } else {
            // An add replaces a base entry only when an earlier remove in this
            // overlay already suppressed it; a brand-new name needs no base
            // suppression entry (and must not accumulate as a tombstone).
            st.added_final[op_name] = &op;
        }
    }
    // Final add order is the order of each surviving entry's last add
    // operation. Re-tracking a name after removing it must not leave a stale
    // or duplicate position in the add list.
    st.add_order.clear();
    st.add_order.reserve(st.added_final.size());
    for (auto& op : st.ops) {
        if (op.kind != 1) continue;
        const std::string_view op_name(op.info.name);
        auto it = st.added_final.find(op_name);
        if (it != st.added_final.end() && it->second == &op) st.add_order.push_back(&op);
    }
    return true;
}
static bool read_overlay_state(const fs::path& root, OverlayState& st) {
    st = OverlayState{};
    auto bytes = filesystem::read_file_checked(root / ".nift/public/tracked-overlay.bin");
    if (!bytes) return false;
    std::string_view payload;
    if (!parse_overlay_header(*bytes, st.header, payload)) return false;
    const std::size_t payload_offset = static_cast<std::size_t>(payload.data() - bytes->data());
    const std::size_t payload_size = payload.size();
    st.payload = std::move(*bytes);
    payload = std::string_view(st.payload.data() + payload_offset, payload_size);
    if (!parse_overlay_ops(payload, st.header.op_count, st)) return false;
    st.exists = true;
    return true;
}
static bool decode_json_string(const char* d, std::size_t end, std::size_t& p, std::string& out) {
    if (p >= end || d[p++] != '"') return false;
    out.clear();
    while (p < end) {
        unsigned char c = static_cast<unsigned char>(d[p++]);
        if (c == '"') return true;
        if (c == '\\') {
            if (p >= end) return false;
            char e = d[p++];
            switch (e) {
                case '"': out.push_back('"'); break; case '\\': out.push_back('\\'); break;
                case '/': out.push_back('/'); break; case 'b': out.push_back('\b'); break;
                case 'f': out.push_back('\f'); break; case 'n': out.push_back('\n'); break;
                case 'r': out.push_back('\r'); break; case 't': out.push_back('\t'); break;
                default: out.push_back(e); break;
            }
        } else out.push_back(static_cast<char>(c));
    }
    return false;
}
static bool skip_json_value(const char* d, std::size_t end, std::size_t& p) {
    auto ws = [&] { while (p < end && (d[p]==' '||d[p]=='\n'||d[p]=='\r'||d[p]=='\t')) ++p; };
    ws(); if (p >= end) return false;
    if (d[p] == '"') { std::string tmp; return decode_json_string(d, end, p, tmp); }
    if (d[p] == '{' || d[p] == '[') {
        char open = d[p], close = open == '{' ? '}' : ']';
        int depth = 0; bool in_string = false, escaped = false;
        for (; p < end; ++p) {
            char c = d[p];
            if (in_string) { if (escaped) escaped = false; else if (c == '\\') escaped = true; else if (c == '"') in_string = false; continue; }
            if (c == '"') { in_string = true; continue; }
            if (c == open) ++depth; else if (c == close) { if (--depth == 0) { ++p; return true; } }
        }
        return false;
    }
    while (p < end && d[p] != ',' && d[p] != '}' && d[p] != ']' && d[p] != ' ' && d[p] != '\n' && d[p] != '\r' && d[p] != '\t') ++p;
    return true;
}
[[maybe_unused]] static bool object_bounds(const char* d, std::size_t size, std::size_t start, std::size_t& end) {
    if (start >= size || d[start] != '{') return false;
    std::size_t p = start; int depth = 0; bool in_string=false, escaped=false;
    for (; p < size; ++p) {
        char c = d[p];
        if (in_string) { if (escaped) escaped=false; else if (c=='\\') escaped=true; else if (c=='\"') in_string=false; continue; }
        if (c == '"') { in_string=true; continue; }
        if (c == '{') ++depth; else if (c == '}') { if (--depth == 0) { end = p + 1; return true; } }
    }
    return false;
}
[[maybe_unused]] static bool decode_entry_object(const char* d, std::size_t start, std::size_t end, TrackedInfo& info) {
    std::size_t p = start;
    auto ws = [&] { while (p < end && (d[p]==' '||d[p]=='\n'||d[p]=='\r'||d[p]=='\t')) ++p; };
    ws(); if (p >= end || d[p++] != '{') return false;
    bool have_name=false, have_title=false;
    while (true) {
        ws(); if (p >= end) return false;
        if (d[p] == '}') { ++p; break; }
        std::string key; if (!decode_json_string(d, end, p, key)) return false;
        ws(); if (p >= end || d[p++] != ':') return false; ws();
        if (key == "name") { if (!decode_json_string(d,end,p,info.name)) return false; have_name=true; }
        else if (key == "title") { if (!decode_json_string(d,end,p,info.title)) return false; have_title=true; }
        else if (key == "template") { if (!decode_json_string(d,end,p,info.template_path)) return false; }
        else { if (!skip_json_value(d,end,p)) return false; }
        ws(); if (p >= end) return false;
        if (d[p] == ',') { ++p; continue; }
        if (d[p] == '}') { ++p; break; }
        return false;
    }
    return have_name && have_title;
}
[[maybe_unused]] static bool locate_json_entry(const fs::path& path, const TrackingIndex& index, std::uint64_t order,
                              std::string_view wanted_name, std::uint64_t& start, std::uint64_t& end) {
#ifndef _WIN32
    if (index.base_count == 0 || order >= index.base_count || index.checkpoint_count == 0) return false;
    const std::size_t ci = static_cast<std::size_t>(order / kTrackIndexCheckpointStride);
    if (ci >= index.checkpoints.size()) return false;
    int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    struct stat st{}; if (::fstat(fd, &st) != 0 || st.st_size <= 0) { ::close(fd); return false; }
    const std::size_t size = static_cast<std::size_t>(st.st_size);
    void* map = ::mmap(nullptr, size, PROT_READ, MAP_PRIVATE, fd, 0);
    ::close(fd);
    if (map == MAP_FAILED) return false;
    const char* d = static_cast<const char*>(map);
    std::size_t p = static_cast<std::size_t>(index.checkpoints[ci]);
    const std::size_t limit = ci + 1 < index.checkpoints.size()
        ? static_cast<std::size_t>(index.checkpoints[ci + 1]) : size;
    auto ws = [&](std::size_t q) { while (q < size && (d[q]==' '||d[q]=='\n'||d[q]=='\r'||d[q]=='\t')) ++q; return q; };
    bool ok = false;
    for (std::size_t scan = 0; scan < kTrackIndexCheckpointStride + 4096; ++scan) {
        p = ws(p);
        if (p >= limit || p >= size || d[p] != '{') break;
        std::size_t bend = 0;
        if (!object_bounds(d, size, p, bend)) break;
        TrackedInfo info;
        if (decode_entry_object(d, p, bend, info) && info.name == wanted_name) {
            start = p; end = bend; ok = true; break;
        }
        p = ws(bend);
        if (p < size && d[p] == ',') ++p;
    }
    ::munmap(map, size);
    return ok;
#else
    (void)path; (void)index; (void)order; (void)wanted_name; (void)start; (void)end; return false;
#endif
}
static thread_local bool tracking_mutation_lock_held = false;
#ifndef _WIN32
// Cross-process advisory lock on the project metadata directory itself. This
// creates no file (zero-mutation status/ProjectState reads stay clean), works on
// read-only trees, and closes the first-access race because readers and writers
// lock the same existing directory inode.
struct TrackingLock {
    int fd = -1;
    ~TrackingLock() { if (fd >= 0) ::close(fd); }
    bool acquire(const fs::path& root, bool exclusive, bool create) {
        (void)create;
        const fs::path directory = root / ".nift";
        fd = ::open(directory.c_str(), O_RDONLY | O_CLOEXEC);
        if (fd < 0) return false;
        return ::flock(fd, exclusive ? LOCK_EX : LOCK_SH) == 0;
    }
};
#else
struct TrackingLock { void* handle = nullptr; ~TrackingLock() { if (handle) CloseHandle(static_cast<HANDLE>(handle)); }
    bool acquire(const fs::path& root, bool exclusive, bool create) {
        const auto path = (root / ".nift/tracking.lock").wstring();
        HANDLE h = CreateFileW(path.c_str(), exclusive || create ? GENERIC_READ|GENERIC_WRITE : GENERIC_READ,
            FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE, nullptr, create ? OPEN_ALWAYS : OPEN_EXISTING,
            FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h == INVALID_HANDLE_VALUE) return false;
        OVERLAPPED ov{}; DWORD flags = exclusive ? LOCKFILE_EXCLUSIVE_LOCK : 0;
        if (!LockFileEx(h, flags, 0, 1, 0, &ov)) { CloseHandle(h); return false; }
        handle = h; return true;
    } };
#endif
[[maybe_unused]] static bool read_wal_backup(const fs::path& root, std::uint64_t& old_size, std::uint64_t& new_overlay_hash,
                            std::vector<std::pair<std::uint64_t, std::string>>& ranges) {
    auto bytes = filesystem::read_file_checked(root / ".nift/public/tracking-wal.bin");
    if (!bytes || bytes->size() < kWalHeaderSize) return false;
    const char* p = bytes->data();
    if (std::memcmp(p, kWalMagic, 16) != 0 || get32(p, 16) != 1) return false;
    old_size = get64(p, 24); new_overlay_hash = get64(p, 32);
    const std::uint32_t count = get32(p, 20);
    const std::uint64_t hash = get64(p, 40);
    if (filesystem::hash_bytes(std::string(p + kWalHeaderSize, bytes->size() - kWalHeaderSize)) != hash) return false;
    std::size_t pos = kWalHeaderSize;
    ranges.clear(); ranges.reserve(count);
    for (std::uint32_t i = 0; i < count; ++i) {
        if (pos + 12 > bytes->size()) return false;
        std::uint64_t off = 0; std::uint32_t len = 0;
        std::memcpy(&off, p + pos, 8); std::memcpy(&len, p + pos + 8, 4); pos += 12;
        if (len > (1u<<20) || pos + len > bytes->size()) return false;
        ranges.emplace_back(off, std::string(p + pos, len)); pos += len;
    }
    return pos == bytes->size();
}
#ifndef _WIN32
static bool sync_file_durable(const fs::path& path) {
    int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    bool ok = true;
    if (::fsync(fd) != 0 && errno != EINVAL && errno != EROFS) ok = false;
    ::close(fd);
    return ok;
}
static bool sync_parent_directory(const fs::path& path) {
    fs::path parent = path.parent_path();
    if (parent.empty()) parent = ".";
    int fd = ::open(parent.c_str(), O_RDONLY | O_CLOEXEC | O_DIRECTORY);
    if (fd < 0) return false;
    bool ok = true;
    if (::fsync(fd) != 0 && errno != EINVAL && errno != EROFS) ok = false;
    ::close(fd);
    return ok;
}
#endif
[[maybe_unused]] static bool write_wal_backup(const fs::path& root, std::uint64_t old_size, std::uint64_t new_overlay_hash,
                             const std::vector<std::pair<std::uint64_t, std::string>>& ranges) {
    std::string body;
    for (const auto& r : ranges) {
        const std::uint32_t len = static_cast<std::uint32_t>(r.second.size());
        body.append(reinterpret_cast<const char*>(&r.first), 8);
        body.append(reinterpret_cast<const char*>(&len), 4);
        body.append(r.second);
    }
    std::string out(kWalHeaderSize, '\0');
    std::memcpy(out.data(), kWalMagic, 16);
    auto p32 = [&](std::size_t at, std::uint32_t v) { std::memcpy(out.data()+at,&v,4); };
    auto p64 = [&](std::size_t at, std::uint64_t v) { std::memcpy(out.data()+at,&v,8); };
    p32(16, 1); p32(20, static_cast<std::uint32_t>(ranges.size())); p64(24, old_size); p64(32, new_overlay_hash);
    p64(40, filesystem::hash_bytes(body));
    out += body;
    const fs::path wal = root / ".nift/public/tracking-wal.bin";
    const fs::path temp = root / ".nift/public/tracking-wal.bin.tmp";
    if (!filesystem::write_file(temp, out)) return false;
    std::error_code ec; fs::rename(temp, wal, ec);
    if (ec) { fs::remove(temp, ec); return false; }
#ifndef _WIN32
    if (!sync_file_durable(wal) || !sync_parent_directory(wal)) return false;
#endif
    return true;
}
#ifndef _WIN32
static bool restore_json_ranges(const fs::path& path, std::uint64_t old_size,
                                const std::vector<std::pair<std::uint64_t, std::string>>& ranges) {
    int fd = ::open(path.c_str(), O_RDWR | O_CLOEXEC);
    if (fd < 0) return false;
    bool ok = true;
    for (const auto& r : ranges) {
        if (!r.second.empty() && ::pwrite(fd, r.second.data(), r.second.size(), static_cast<off_t>(r.first)) != static_cast<ssize_t>(r.second.size())) ok = false;
    }
    if (::ftruncate(fd, static_cast<off_t>(old_size)) != 0) ok = false;
    if (ok && ::fsync(fd) != 0 && errno != EINVAL && errno != EROFS) ok = false;
    ::close(fd);
    return ok;
}
#endif
static bool recover_tracking_transaction(const fs::path& root) {
#ifndef _WIN32
    const fs::path wal_path = root / ".nift/public/tracking-wal.bin";
    if (!fs::exists(wal_path)) return true;
    TrackingLock lock;
    if (!tracking_mutation_lock_held) {
        if (!lock.acquire(root, true, true)) return false;
    }
    if (!fs::exists(wal_path)) return true;
    std::uint64_t old_size = 0, new_overlay_hash = 0;
    std::vector<std::pair<std::uint64_t, std::string>> ranges;
    if (!read_wal_backup(root, old_size, new_overlay_hash, ranges)) {
        // A torn WAL can only come from a crash before the JSON was touched.
        std::error_code ec; fs::remove(wal_path, ec);
        return true;
    }
    const fs::path json_path = root / ".nift/tracked.json";
    const fs::path overlay_path = root / ".nift/public/tracked-overlay.bin";
    bool committed = false;
    auto ov = filesystem::read_file_checked(overlay_path);
    if (ov) {
        OverlayHeader h; std::string_view payload;
        if (parse_overlay_header(*ov, h, payload) && h.payload_hash == new_overlay_hash &&
            head_stamp_matches(h, source_stamp_of(json_path))) committed = true;
    }
    if (!committed) {
        if (!fs::exists(json_path) || !restore_json_ranges(json_path, old_size, ranges)) {
            // Keep the WAL for a later recovery attempt rather than reporting
            // a consistent state that was never restored.
            return false;
        }
        // The JSON was rolled back to its pre-mutation contents. If a valid
        // overlay existed for that pre-mutation state (the mutated operation
        // crashed before publishing its replacement overlay), keep it usable
        // by refreshing its head stamp to the restored file identity instead
        // of forcing a full registry parse.
        auto existing_overlay = filesystem::read_file_checked(overlay_path);
        if (existing_overlay) {
            OverlayHeader oh; std::string_view payload;
            bool kept = false;
            const SourceStamp restored = source_stamp_of(json_path);
            if (parse_overlay_header(*existing_overlay, oh, payload) && restored.valid &&
                oh.head_size == old_size && static_cast<std::uint64_t>(restored.size) == old_size) {
                oh.head_size = restored.size;
                oh.head_mtime_sec = restored.mtime_seconds;
                oh.head_mtime_ns = restored.mtime_nanoseconds;
                oh.head_ctime_sec = restored.ctime_seconds;
                oh.head_ctime_ns = restored.ctime_nanoseconds;
                std::string refreshed(kOverlayHeaderSize, '\0');
                put_header(refreshed, oh);
                refreshed.append(payload.data(), payload.size());
                const fs::path temp = root / ".nift/public/tracked-overlay.bin.tmp";
                if (filesystem::write_file(temp, refreshed)) {
                    std::error_code rename_ec;
                    fs::rename(temp, overlay_path, rename_ec);
                    if (!rename_ec) {
                        kept = true;
#ifndef _WIN32
                        (void)sync_file_durable(overlay_path);
                        (void)sync_parent_directory(overlay_path);
#endif
                    } else fs::remove(temp, rename_ec);
                }
            }
            if (!kept) {
                std::error_code remove_ec; fs::remove(overlay_path, remove_ec);
            }
        }
    }
    std::error_code ec; fs::remove(wal_path, ec);
    if (ec) return false;
    (void)sync_parent_directory(wal_path);
    (void)sync_parent_directory(overlay_path);
    return true;
#else
    (void)root; return true;
#endif
}
[[maybe_unused]] static void test_tracking_crash(const char* point) {
    static const char* const spec = std::getenv("NIFT_TEST_TRACKING_CRASH_AT");
    if (spec && std::strcmp(spec, point) == 0) {
#ifdef _WIN32
        std::_Exit(137);
#else
        ::kill(::getpid(), SIGKILL);
#endif
    }
}
} // namespace

#ifndef _WIN32
static bool load_tracked_targets_batch_impl(const fs::path& root, const Config& config,
                                            const std::vector<std::string>& requested_names,
                                            std::vector<TrackedInfo>& entries,
                                            std::vector<unsigned char>& found_flags,
                                            std::size_t& total_count, std::string& error,
                                            const OverlayState* preloaded_overlay);
#endif

void clear_tracking_overlay(const fs::path& root) {
    std::error_code ec;
    fs::remove(root / ".nift/public/tracked-overlay.bin", ec);
    fs::remove(root / ".nift/public/tracked-overlay.bin.tmp", ec);
    fs::remove(root / ".nift/public/tracking-wal.bin", ec);
    fs::remove(root / ".nift/public/tracking-wal.bin.tmp", ec);
    fs::remove(root / ".nift/public/tracking-index.bin", ec);
}

#ifndef _WIN32
static bool sidecar_in_directory(const fs::path& dir) {
    DIR* handle = ::opendir(dir.c_str());
    if (!handle) return false;
    bool any = false;
    while (const auto* entry = ::readdir(handle)) {
        const std::string_view name(entry->d_name);
        for (const std::string_view suffix : {".build.f", ".pre-build.f", ".post-build.f", "-pre-build.f", "-post-build.f"})
            if (name.size() >= suffix.size() && name.substr(name.size() - suffix.size()) == suffix) { any = true; break; }
        if (any) break;
    }
    ::closedir(handle);
    return any;
}
#endif
[[maybe_unused]] static bool try_load_tracking_overlay(const fs::path& root, const Config& config,
                                      std::vector<TrackedInfo>& tracked) {
#ifndef _WIN32
    OverlayState st;
    if (!read_overlay_state(root, st)) return false;
    const SourceStamp stamp = source_stamp_of(root / ".nift/tracked.json");
    if (!head_stamp_matches(st.header, stamp)) return false;
    std::string fast_content_dir, fast_output_dir;
    if (!simple_dir_string(config.content_dir, fast_content_dir) ||
        !simple_dir_string(config.output_dir, fast_output_dir)) return false;
    SourceStamp base_stamp{st.header.base_source_size,
                           static_cast<std::int64_t>(st.header.base_mtime_sec), st.header.base_mtime_ns,
                           static_cast<std::int64_t>(st.header.base_ctime_sec), st.header.base_ctime_ns, true};
    std::vector<TrackedInfo> base;
    if (!try_load_tracked_cache(root, config, base, st.header.base_source_hash, tracked_config_hash(config),
                                st.header.base_source_size, fast_content_dir, nullptr, nullptr, &base_stamp)) return false;
    if (base.size() != st.header.base_count) return false;
    std::unordered_map<std::string, bool> sidecar_dirs;
    auto matches_mapped_path = [](std::string_view dir, std::string_view mapped, std::string_view ext,
                                  const std::string& path) {
        if (path.size() != dir.size() + mapped.size() + ext.size()) return false;
        return std::string_view(path).substr(0, dir.size()) == dir &&
               std::string_view(path).substr(dir.size(), mapped.size()) == mapped &&
               std::string_view(path).substr(dir.size() + mapped.size()) == ext;
    };
    for (const OverlayOp* op : st.add_order) {
        const TrackedInfo& info = op->info;
        std::string mapped_storage;
        std::string_view mapped = info.name;
        if (info.name == "/") mapped = "index";
        else if (!info.name.empty() && info.name.back() == '/') {
            mapped_storage = info.name;
            mapped_storage += "index";
            mapped = mapped_storage;
        }
        if (!info.template_path.empty() &&
            (matches_mapped_path(fast_content_dir, mapped, config.content_ext, info.template_path) ||
             matches_mapped_path(fast_output_dir, mapped, config.output_ext, info.template_path))) return false;
#ifndef _WIN32
        const std::string content_rel = fast_content_dir + std::string(mapped) + config.content_ext;
        const std::size_t slash = content_rel.find_last_of('/');
        const fs::path parent_dir = slash == std::string::npos
            ? root / "." : root / fs::path(content_rel.substr(0, slash));
        const std::string dir_key = parent_dir.string();
        const auto cached = sidecar_dirs.find(dir_key);
        bool has_sidecar = false;
        if (cached != sidecar_dirs.end()) has_sidecar = cached->second;
        else {
            has_sidecar = sidecar_in_directory(parent_dir);
            sidecar_dirs.emplace(dir_key, has_sidecar);
        }
        if (has_sidecar) return false;
#endif
    }
    tracked.clear(); tracked.reserve(base.size() + st.add_order.size());
    for (auto& info : base) if (!st.base_suppressed.count(info.name)) tracked.emplace_back(std::move(info));
    std::size_t add_order = 0;
    for (OverlayOp* op : st.add_order) {
        TrackedInfo info = std::move(op->info);
        info.order = st.header.base_count + add_order++;
        tracked.emplace_back(std::move(info));
    }
    if (tracked.size() != st.header.final_count) return false;
    for (std::size_t i = 0; i < tracked.size(); ++i) tracked[i].order = i;
    return true;
#else
    (void)root; (void)config; (void)tracked; return false;
#endif
}

static bool tracking_cache_lookup_one(const fs::path& root, const Config& config,
                                      const std::string& name, TrackedInfo& out, bool& found,
                                      std::size_t& base_count) {
    std::vector<TrackedInfo> entries; std::size_t count = 0; std::string error;
    if (!load_tracked_targets(root, config, {name}, entries, count, error)) return false;
    base_count = count;
    found = false;
    for (auto& e : entries) if (e.name == name) { out = std::move(e); found = true; break; }
    return true;
}

bool tracking_overlay_metadata_matches(const fs::path& root, const Config& config,
                                       std::size_t page_cache_count) {
    (void)config;
    if (!recover_tracking_transaction(root)) return false;
    TrackingLock read_lock; (void)read_lock.acquire(root, false, true);
    OverlayState st;
    if (!read_overlay_state(root, st)) return false;
    const SourceStamp stamp = source_stamp_of(root / ".nift/tracked.json");
    return head_stamp_matches(st.header, stamp) && st.header.base_count == page_cache_count;
}

bool tracking_index_available(const fs::path& root, const Config& config) {
    if (!recover_tracking_transaction(root)) return false;
    TrackingLock read_lock; (void)read_lock.acquire(root, false, true);
    TrackingIndex idx;
    if (!try_load_tracking_index(root, config, idx)) return false;
    OverlayHeader h;
    const SourceStamp stamp = source_stamp_of(root / ".nift/tracked.json");
    OverlayState st;
    if (read_overlay_state(root, st)) {
        if (!head_stamp_matches(st.header, stamp)) return false;
        if (st.header.base_source_hash != idx.base_source_hash || st.header.base_source_size != idx.base_source_size ||
            st.header.base_count != idx.base_count || st.header.base_count != idx.base_count) return false;
    } else if (!read_base_cache_header(root, config, stamp, stamp.size, h) ||
               h.base_source_hash != idx.base_source_hash || h.base_source_size != idx.base_source_size ||
               h.base_count != idx.base_count) return false;
    return true;
}

bool lookup_tracking_entry(const fs::path& root, const Config& config, const std::string& name,
                           TrackedInfo& out, bool& found, std::size_t* total_count) {
    if (!recover_tracking_transaction(root)) return false;
    std::size_t count = 0;
    if (!tracking_cache_lookup_one(root, config, name, out, found, count)) return false;
    if (total_count) *total_count = count;
    return true;
}

static void tracking_path_aliases(const TrackedInfo& candidate, std::vector<std::string>& aliases) {
    const std::string mapped = mapped_name(candidate);
    aliases.push_back(mapped);
    if (mapped == "index") {
        aliases.push_back("/");
        aliases.push_back("index");
    } else if (mapped.size() > 6 && mapped.compare(mapped.size() - 6, 6, "/index") == 0) {
        aliases.push_back(mapped.substr(0, mapped.size() - 5));  // trailing slash alias
    }
}

bool tracking_conflict_lookup_names(const TrackedInfo& candidate,
                                    std::vector<std::string>& names) {
    names.clear();
    if (!candidate.content_ext_value().empty() || !candidate.output_ext_value().empty()) return false;
    if (!simple_tracked_name(candidate.name)) return false;
    tracking_path_aliases(candidate, names);
    return true;
}

bool tracking_conflicts_with_path(const fs::path& root, const Config& config, const TrackedInfo& candidate,
                                  const std::string& ignored_name, bool& conflict, bool& indexed_ok) {
#ifndef _WIN32
    indexed_ok = false; conflict = false;
    if (!candidate.content_ext_value().empty() || !candidate.output_ext_value().empty()) return false;
    if (!simple_tracked_name(candidate.name)) return false;
    const std::string mapped = mapped_name(candidate);
    std::vector<std::string> aliases;
    aliases.push_back(mapped);
    if (mapped == "index") { aliases.push_back("/"); aliases.push_back("index"); }
    else if (mapped.size() > 6 && mapped.compare(mapped.size() - 6, 6, "/index") == 0) {
        aliases.push_back(mapped.substr(0, mapped.size() - 5)); // trailing slash alias
    }
    std::unordered_set<std::string> seen;
    for (const auto& alias : aliases) {
        if (alias == candidate.name || alias == ignored_name || !seen.insert(alias).second) continue;
        TrackedInfo existing; bool found = false; std::size_t count = 0;
        if (!tracking_cache_lookup_one(root, config, alias, existing, found, count)) return false;
        if (found) { conflict = true; indexed_ok = true; return true; }
    }
    indexed_ok = true;
    return true;
#else
    (void)root; (void)config; (void)candidate; (void)ignored_name; conflict=false; indexed_ok=false; return false;
#endif
}

static void append_escaped_json(std::string& out, const std::string& value) {
    json::Document::append_escaped_string(out, value);
}

static bool render_tracked_entry_json(std::string& out, const TrackedInfo& info) {
    out += "{\"name\":\"";
    append_escaped_json(out, info.name);
    out += "\",\"title\":\"";
    append_escaped_json(out, info.title);
    out.push_back('"');
    if (!info.template_path.empty()) {
        out += ",\"template\":\"";
        append_escaped_json(out, info.template_path);
        out.push_back('"');
    }
    if (!info.content_ext_value().empty()) {
        out += ",\"content-ext\":\"";
        append_escaped_json(out, info.content_ext_value());
        out.push_back('"');
    }
    if (!info.output_ext_value().empty()) {
        out += ",\"output-ext\":\"";
        append_escaped_json(out, info.output_ext_value());
        out.push_back('"');
    }
    if (info.minify_value().has_value()) {
        out += ",\"minify\":";
        out += *info.minify_value() ? "true" : "false";
    }
    if (info.paginate_value().has_value()) {
        out += ",\"paginate\":{\"items-per-page\":";
        out += std::to_string(info.paginate_value()->items_per_page);
        if (info.paginate_value()->template_path.has_value()) {
            out += ",\"template\":\"";
            append_escaped_json(out, *info.paginate_value()->template_path);
            out.push_back('"');
        }
        if (info.paginate_value()->separator_path.has_value()) {
            out += ",\"separator\":\"";
            append_escaped_json(out, *info.paginate_value()->separator_path);
            out.push_back('"');
        }
        out.push_back('}');
    }
    if (info.type_value().has_value()) {
        out += ",\"type\":\"";
        append_escaped_json(out, *info.type_value());
        out.push_back('"');
    }
    if (info.frontmatter_value().has_value()) {
        out += ",\"frontmatter\":\"";
        append_escaped_json(out, *info.frontmatter_value());
        out.push_back('"');
    }
    for (const auto& hook : info.build_hooks_value()) {
        out += ",\"";
        append_escaped_json(out, hook.first);
        out += "\":\"";
        append_escaped_json(out, hook.second);
        out.push_back('"');
    }
    if (!info.pipeline().depends.empty()) {
        out += ",\"depends\":[";
        bool first = true;
        for (const auto& name : info.pipeline().depends) {
            if (!first) out.push_back(',');
            first = false;
            out.push_back('"');
            append_escaped_json(out, name);
            out.push_back('"');
        }
        out.push_back(']');
    }
    out.push_back('}');
    return true;
}
[[maybe_unused]] static bool render_added_entry_json(std::string& out, const TrackedInfo& info) {
    return render_tracked_entry_json(out, info);
}

bool tracking_template_conflicts(const fs::path& root, const Config& config, const TrackedInfo& info) {
    if (info.template_path.empty()) return false;
    const fs::path template_path = (root / info.template_path).lexically_normal();
    return content_path_of(root, config, info).lexically_normal() == template_path ||
           output_path_of(root, config, info).lexically_normal() == template_path;
}

static bool write_tracking_json_durable(const fs::path& root, const std::string& contents) {
    const fs::path json_path = root / ".nift/tracked.json";
    static std::atomic<unsigned long long> temp_counter{0};
    const fs::path temp = root / (".nift/tracked.json.nift-tmp-" +
        std::to_string(current_process_id_for_temp()) + "-" +
        std::to_string(temp_counter.fetch_add(1, std::memory_order_relaxed)));
    if (!filesystem::write_file(temp, contents)) return false;
#ifndef _WIN32
    if (!sync_file_durable(temp)) { std::error_code ec; fs::remove(temp, ec); return false; }
#endif
    if (!filesystem::replace_file_atomic(temp, json_path)) {
        std::error_code ec; fs::remove(temp, ec); return false;
    }
#ifndef _WIN32
    if (!sync_parent_directory(json_path)) return false;
#endif
    return true;
}

[[maybe_unused]] static bool reset_to_canonical_json(const fs::path& root, const Config& config, std::vector<TrackedInfo>& tracked) {
    (void)config;
    std::string out = "{\"tracked\":[";
    bool first = true;
    for (const auto& info : tracked) {
        if (!first) out.push_back(',');
        first = false;
        render_tracked_entry_json(out, info);
    }
    out += "]}\n";
    if (!write_tracking_json_durable(root, out)) return false;
    std::error_code ec;
    fs::remove(root / ".nift/public/tracked-cache.bin", ec);
    fs::remove(root / ".nift/public/tracking-index.bin", ec);
    clear_tracking_overlay(root);
    // Rebuild the indexed base cache and layout index for the compacted JSON so
    // subsequent mutations stay on the lightweight path instead of hitting a
    // full-registry rewrite cliff after compaction.
    const fs::path json_path = root / ".nift/tracked.json";
    const SourceStamp new_stamp = source_stamp_of(json_path);
    std::error_code size_ec;
    const auto raw_size = fs::file_size(json_path, size_ec);
    if (!size_ec && new_stamp.valid) {
        const std::uint64_t source_size = static_cast<std::uint64_t>(raw_size);
        const std::uint64_t source_hash = filesystem::hash_path_streamed(json_path);
        const std::uint64_t source_digest = source_digest_from_file(json_path, source_size);
        if (source_hash != 0 && source_digest != 0 &&
            write_tracked_cache(root, source_size, source_hash, tracked_config_hash(config),
                                tracked, new_stamp, source_digest)) {
            (void)ensure_tracking_index(root, config, tracked);
        }
    }
    return true;
}

bool mutate_tracking_registry(const fs::path& root, const Config& config,
                              const std::vector<TrackingMutation>& mutations, std::string* error,
                              bool* unsupported) {
    if (unsupported) *unsupported = false;
#ifndef _WIN32
    if (mutations.empty()) return true;
    const auto unsupported_failure = [&]() { if (unsupported) *unsupported = true; return false; };
    const auto invalid_failure = [&](std::string message) {
        if (error) *error = std::move(message);
        return false;
    };
    if (!recover_tracking_transaction(root)) { if (error) *error = "could not recover interrupted tracking mutation"; return false; }
    TrackingLock lock;
    if (!lock.acquire(root, true, true)) { if (error) *error = "could not acquire tracking mutation lock"; return false; }
    struct HeldFlag { bool previous; ~HeldFlag() { tracking_mutation_lock_held = previous; } } held{tracking_mutation_lock_held};
    tracking_mutation_lock_held = true;
    const fs::path json_path = root / ".nift/tracked.json";
    const fs::path overlay_path = root / ".nift/public/tracked-overlay.bin";
    const SourceStamp old_stamp = source_stamp_of(json_path);
    if (!old_stamp.valid) return unsupported_failure();
    OverlayState st;
    bool existing = read_overlay_state(root, st);
    OverlayHeader h;
    std::size_t base_count = 0;
    if (existing) {
        if (!head_stamp_matches(st.header, old_stamp)) return unsupported_failure();
        h = st.header;
        base_count = h.base_count;
    } else {
        OverlayHeader bh;
        if (!read_base_cache_header(root, config, old_stamp, old_stamp.size, bh)) return unsupported_failure();
        h = bh;
        base_count = h.base_count;
    }
    const std::size_t current_count = existing ? h.final_count : base_count;
    TrackingIndex index;
    if (!try_load_tracking_index(root, config, index) ||
        index.base_source_hash != h.base_source_hash ||
        index.base_source_size != h.base_source_size ||
        index.base_count != h.base_count) return unsupported_failure();
    std::size_t adds = 0, removes = 0;
    std::unordered_set<std::string> seen_mutations;
    for (const auto& m : mutations) {
        if (!seen_mutations.insert(m.info.name).second)
            return invalid_failure("duplicate tracked mutation name '" + m.info.name + "'");
        if (m.kind == TrackingMutation::Kind::Add) {
            ++adds;
            if (!valid_tracked_name(m.info.name))
                return invalid_failure("tracked name must stay inside the configured content/output directories");
            if (!simple_tracked_name(m.info.name)) return unsupported_failure();
            if (tracking_template_conflicts(root, config, m.info))
                return invalid_failure("tracked template path cannot be the same as its content or output path");
            if (m.info.type_value() || m.info.frontmatter_value() || !m.info.content_ext_value().empty() ||
                !m.info.output_ext_value().empty() || m.info.minify_value().has_value() ||
                m.info.paginate_value().has_value() || !m.info.build_hooks_value().empty() ||
                !m.info.pipeline().depends.empty() || !m.info.pipeline().discovered_hooks.empty() ||
                !simple_relative_string(m.info.template_path)) return unsupported_failure();
        } else {
            ++removes;
        }
    }
    if (removes > current_count || adds > (1u << 27) ||
        current_count + adds < current_count || current_count + adds > (1u << 27))
        return unsupported_failure();
    std::unordered_map<std::string, std::uint64_t> remove_orders;
    {
        // Resolve all mutation names and add-path aliases against one validated
        // cache/overlay snapshot instead of reopening the overlay per entry.
        std::vector<std::string> lookup_names;
        std::vector<std::vector<std::string>> add_aliases(mutations.size());
        lookup_names.reserve(mutations.size() * 2);
        for (std::size_t i = 0; i < mutations.size(); ++i) {
            lookup_names.push_back(mutations[i].info.name);
            if (mutations[i].kind == TrackingMutation::Kind::Add) {
                tracking_path_aliases(mutations[i].info, add_aliases[i]);
                for (const auto& alias : add_aliases[i])
                    if (alias != mutations[i].info.name) lookup_names.push_back(alias);
            }
        }
        std::vector<TrackedInfo> lookup_entries;
        std::vector<unsigned char> lookup_present;
        std::size_t lookup_total = 0;
        std::string lookup_error;
        if (!load_tracked_targets_batch_impl(root, config, lookup_names, lookup_entries, lookup_present,
                                              lookup_total, lookup_error, existing ? &st : nullptr))
            return unsupported_failure();
        std::unordered_map<std::string, std::size_t> lookup_index;
        lookup_index.reserve(lookup_names.size() * 2);
        for (std::size_t i = 0; i < lookup_names.size(); ++i)
            lookup_index.emplace(lookup_names[i], i);
        std::unordered_set<std::string> removed_so_far;
        for (std::size_t i = 0; i < mutations.size(); ++i) {
            const auto& m = mutations[i];
            const auto own = lookup_index.find(m.info.name);
            if (own == lookup_index.end()) return unsupported_failure();
            const bool found = lookup_present[own->second] != 0;
            if (m.kind == TrackingMutation::Kind::Add) {
                if (found) return invalid_failure("already tracking '" + m.info.name + "'");
                std::unordered_set<std::string> seen_alias;
                for (const auto& alias : add_aliases[i]) {
                    if (alias == m.info.name || !seen_alias.insert(alias).second) continue;
                    if (removed_so_far.count(alias)) continue;
                    const auto it = lookup_index.find(alias);
                    if (it == lookup_index.end()) continue;
                    if (lookup_present[it->second])
                        return invalid_failure("tracked name resolves to a content/output path already managed by another tracked name");
                }
            } else {
                if (!found) return unsupported_failure();
                removed_so_far.insert(m.info.name);
                remove_orders[m.info.name] = lookup_entries[own->second].order;
            }
        }
    }
    const std::size_t final_count = current_count + adds - removes;
    const bool explicit_full_compaction =
        std::getenv("NIFT_TRACKING_OVERLAY_MAX_OPS") != nullptr ||
        std::getenv("NIFT_TRACKING_OVERLAY_MAX_BYTES") != nullptr;
    if (explicit_full_compaction &&
        ((h.op_count + mutations.size() > max_overlay_ops()) || (st.payload.size() > max_overlay_bytes()))) {
        // Explicit maintenance compaction: materialise once, write canonical
        // JSON atomically and retire derived caches; next open rebuilds them.
        std::vector<TrackedInfo> tracked;
        std::string compaction_error;
        if (!load_tracking(root, config, tracked, compaction_error)) return false;
        if (tracked.size() != current_count) return false;
        for (const auto& m : mutations) {
            if (m.kind == TrackingMutation::Kind::Remove) {
                auto it = std::find_if(tracked.begin(), tracked.end(), [&](const TrackedInfo& t){ return t.name == m.info.name; });
                if (it == tracked.end()) return false;
                tracked.erase(it);
            } else {
                if (std::any_of(tracked.begin(), tracked.end(), [&](const TrackedInfo& t){ return t.name == m.info.name; })) return false;
                tracked.push_back(m.info);
            }
        }
        return reset_to_canonical_json(root, config, tracked);
    }
    // Map backup ranges and patch plan.
    std::vector<std::pair<std::uint64_t, std::uint64_t>> remove_spans;
    std::unordered_set<std::uint64_t> remove_starts;
    for (const auto& m : mutations) {
        if (m.kind != TrackingMutation::Kind::Remove) continue;
        std::uint64_t rs = 0, re = 0;
        auto added_it = st.added_final.find(std::string_view(m.info.name));
        if (added_it != st.added_final.end()) {
            rs = added_it->second->json_start;
            re = rs + added_it->second->json_len;
        } else {
            std::uint64_t order = remove_orders.count(m.info.name) ? remove_orders[m.info.name] : m.info.order;
            if (order >= base_count || !locate_json_entry(json_path, index, order, m.info.name, rs, re))
                return unsupported_failure();
        }
        if (rs == 0 || re <= rs) return false;
        remove_spans.emplace_back(rs, re);
        remove_starts.insert(rs);
    }
    std::sort(remove_spans.begin(), remove_spans.end());
    for (std::size_t i = 1; i < remove_spans.size(); ++i)
        if (remove_spans[i].first == remove_spans[i-1].first) return false;
    // Read the whole JSON registry read-only through mmap for bounded span work.
    int fd = ::open(json_path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    struct stat fst{}; if (::fstat(fd, &fst) != 0 || fst.st_size <= 0) { ::close(fd); return false; }
    const std::size_t json_size = static_cast<std::size_t>(fst.st_size);
    void* map = ::mmap(nullptr, json_size, PROT_READ, MAP_PRIVATE, fd, 0);
    ::close(fd);
    if (map == MAP_FAILED) return false;
    const char* d = static_cast<const char*>(map);
    auto ws_f = [&](std::size_t q) { while (q < json_size && (d[q]==' '||d[q]=='\n'||d[q]=='\r'||d[q]=='\t')) ++q; return q; };
    std::size_t array_close = static_cast<std::size_t>(index.array_close);
    if (existing) {
        if (h.version == kOverlayVersion) {
            if (h.array_close == 0 || h.array_close >= json_size) {
                ::munmap(map, json_size);
                return unsupported_failure();
            }
            // Authenticated v3 header records the live array-close position;
            // net compaction can remove the most recently appended entry.
            array_close = static_cast<std::size_t>(h.array_close);
        } else {
            // Legacy v2 overlay files did not carry the current array close:
            // derive it from the last recorded add (history retained by that
            // writer).
            std::uint64_t appended_end = 0;
            for (const auto& op : st.ops) {
                if (op.kind != 1) continue;
                if (op.json_start > json_size || op.json_len > json_size - op.json_start) {
                    ::munmap(map, json_size);
                    return unsupported_failure();
                }
                appended_end = std::max(appended_end, op.json_start + op.json_len);
            }
            if (appended_end != 0) {
                if (appended_end >= json_size) { ::munmap(map, json_size); return unsupported_failure(); }
                array_close = static_cast<std::size_t>(appended_end);
            }
        }
    }
    if (array_close >= json_size || d[array_close] != ']') {
        ::munmap(map, json_size);
        return unsupported_failure();
    }
    struct PatchRange { std::uint64_t begin, end; std::string fill; };
    std::vector<PatchRange> blanks;
    std::vector<std::pair<std::uint64_t,std::uint64_t>> suffix_set; // trailing removed spans
    // Resolve each removed span's following surviving object from right to
    // left. Contiguous removed entries inherit the next span's outcome, so a
    // trailing batch is O(n) instead of rescanning every later object per span.
    struct SpanOutcome { bool suffix = false; std::uint64_t next_start = 0; };
    std::vector<SpanOutcome> span_outcomes(remove_spans.size());
    for (std::size_t i = remove_spans.size(); i-- > 0;) {
        const auto& sp = remove_spans[i];
        std::size_t q = ws_f(static_cast<std::size_t>(sp.second));
        while (q < json_size) {
            q = ws_f(q);
            if (q >= json_size) break;
            if (d[q] == ',') { ++q; continue; }
            break;
        }
        if (q >= json_size || d[q] == ']') {
            span_outcomes[i].suffix = true;
        } else if (d[q] == '{') {
            if (i + 1 < remove_spans.size() && remove_spans[i + 1].first == q)
                span_outcomes[i] = span_outcomes[i + 1];
            else
                span_outcomes[i].next_start = q;
        } else {
            span_outcomes[i].suffix = true;
        }
    }
    for (std::size_t i = 0; i < remove_spans.size(); ++i) {
        const auto& sp = remove_spans[i];
        if (span_outcomes[i].suffix) suffix_set.push_back(sp);
        else blanks.push_back({sp.first, span_outcomes[i].next_start, {}});
    }
    if (!suffix_set.empty()) {
        // All suffix removals collapse into one range from previous survivor's
        // end (or the first removed start) to the end of the last removed object.
        std::uint64_t first_start = suffix_set.front().first;
        std::uint64_t last_end = suffix_set.back().second;
        std::size_t q = ws_f(static_cast<std::size_t>(first_start));
        // Find previous non-whitespace/comma token before first_start.
        std::size_t b = static_cast<std::size_t>(first_start);
        while (b > 0 && (d[b-1]==' '||d[b-1]=='\n'||d[b-1]=='\r'||d[b-1]=='\t'||d[b-1]==',')) --b;
        if (b > 0 && d[b-1] == '}') {
            // Back up to matching object close already at b; blank from b to last_end.
            blanks.push_back({b, last_end, {}});
        } else if (b > 0 && d[b-1] == '[') {
            blanks.push_back({first_start, last_end, {}});
        } else { ::munmap(map,json_size); return unsupported_failure(); }
        (void)q;
    }
    // Merge blank ranges and build old-byte backups.
    std::sort(blanks.begin(), blanks.end(), [](const PatchRange& a, const PatchRange& b){ return a.begin < b.begin; });
    std::vector<PatchRange> merged;
    for (auto& r : blanks) {
        if (!merged.empty() && r.begin <= merged.back().end) merged.back().end = std::max(merged.back().end, r.end);
        else merged.push_back(r);
    }
    for (auto& r : merged) r.fill.assign(static_cast<std::size_t>(r.end - r.begin), ' ');
    std::vector<std::pair<std::uint64_t,std::string>> backups;
    for (const auto& r : merged) backups.emplace_back(r.begin, std::string(d + r.begin, static_cast<std::size_t>(r.end - r.begin)));
    std::string append_bytes;
    std::vector<std::pair<std::uint64_t,std::size_t>> added_spans; // offset within append_bytes + len
    const std::size_t active_after_remove = current_count - removes;
    std::size_t add_index = 0;
    for (const auto& m : mutations) {
        if (m.kind != TrackingMutation::Kind::Add) continue;
        if (active_after_remove > 0 || add_index > 0) append_bytes.push_back(',');
        const std::size_t obj_start = append_bytes.size();
        render_added_entry_json(append_bytes, m.info);
        const std::size_t obj_len = append_bytes.size() - obj_start;
        added_spans.emplace_back(append_bytes.size() - obj_len, obj_len);
        ++add_index;
    }
    if (!append_bytes.empty()) {
        backups.emplace_back(array_close, std::string(d + array_close, json_size - array_close));
        append_bytes.append(d + array_close, json_size - array_close);
    }
    ::munmap(map, json_size);
    // Build the new overlay from the final net delta rather than appending
    // every historical operation. This keeps churn (add/remove/re-add) and
    // batch additions from growing the overlay without bound, and avoids a
    // full registry rewrite on large tracking batches. An entry that overrides
    // a previously removed base entry retains its base-suppression op.
    struct NetAdd {
        const TrackedInfo* info = nullptr;
        std::uint64_t json_start = 0;
        std::uint32_t json_len = 0;
    };
    std::vector<NetAdd> net_adds;
    std::unordered_set<std::string_view> removed_this_batch;
    for (const auto& m : mutations)
        if (m.kind == TrackingMutation::Kind::Remove) removed_this_batch.insert(m.info.name);
    net_adds.reserve(st.add_order.size() + adds);
    for (const OverlayOp* op : st.add_order) {
        if (removed_this_batch.count(std::string_view(op->info.name))) continue;
        net_adds.push_back({&op->info, op->json_start, op->json_len});
    }
    std::size_t add_ptr = 0;
    for (const auto& m : mutations) {
        if (m.kind != TrackingMutation::Kind::Add) continue;
        const std::uint64_t start = static_cast<std::uint64_t>(array_close + added_spans[add_ptr].first);
        const std::uint32_t len = static_cast<std::uint32_t>(added_spans[add_ptr].second);
        net_adds.push_back({&m.info, start, len});
        ++add_ptr;
    }
    std::unordered_set<std::string_view> final_base_suppressed = st.base_suppressed;
    std::unordered_set<std::string_view> final_added_names;
    final_added_names.reserve(net_adds.size());
    for (const auto& add : net_adds) final_added_names.insert(add.info->name);
    for (const auto& m : mutations) {
        if (m.kind != TrackingMutation::Kind::Remove) continue;
        if (st.added_final.find(std::string_view(m.info.name)) == st.added_final.end())
            final_base_suppressed.insert(m.info.name);
    }
    std::string new_payload;
    new_payload.reserve(st.payload.size() + mutations.size() * 96);
    std::size_t overlay_ops = 0;
    auto add_remove_op = [&](std::string_view name) {
        append_op(new_payload, 2, 0, 0, TrackedInfo{std::string(name), {}, {}, {}});
        ++overlay_ops;
    };
    for (const auto& add : net_adds) {
        if (final_base_suppressed.count(add.info->name)) add_remove_op(add.info->name);
        append_op(new_payload, 1, add.json_start, add.json_len, *add.info);
        ++overlay_ops;
    }
    for (const auto& name : final_base_suppressed) {
        if (!final_added_names.count(name)) add_remove_op(name);
    }
    h.final_count = static_cast<std::uint32_t>(final_count);
    h.op_count = static_cast<std::uint32_t>(overlay_ops);
    h.payload_size = new_payload.size();
    h.version = kOverlayVersion;
    h.array_close = static_cast<std::uint64_t>(array_close);
    if (!append_bytes.empty()) {
        const std::size_t suffix_bytes = json_size - array_close;
        h.array_close = static_cast<std::uint64_t>(array_close + append_bytes.size() - suffix_bytes);
    }
    h.payload_hash = overlay_payload_hash(h.version, h.array_close, new_payload);
    std::string new_overlay(kOverlayHeaderSize, '\0');
    // Placeholder header; final head stamp is filled after applying JSON patch.
    std::string final_overlay;
    // Compute new file size/stamp after patch requires applying; write WAL first
    // with a two-phase new overlay hash? We need overlay hash up front for
    // recovery; build final overlay with a provisional head then update stamp
    // after patch and recompute hash impossible for WAL. Instead write overlay
    // after JSON and WAL records the *overlay payload hash* plus target stamp;
    // recovery checks overlay head matches JSON and payload hash matches.
    {
        new_overlay.assign(kOverlayHeaderSize, '\0');
        put_header(new_overlay, h);
        new_overlay += new_payload;
    }
    // WAL does not require new overlay full-file hash: it records new payload
    // hash at offset 32 and recovery verifies overlay header payload hash too.
    const std::uint64_t provisional_hash = h.payload_hash;
    if (!write_wal_backup(root, json_size, provisional_hash, backups)) return false;
    test_tracking_crash("after-wal");
    int wfd = ::open(json_path.c_str(), O_RDWR | O_CLOEXEC);
    if (wfd < 0) return false;
    bool patch_ok = true;
    for (const auto& r : merged) {
        if (!r.fill.empty() && ::pwrite(wfd, r.fill.data(), r.fill.size(), static_cast<off_t>(r.begin)) != static_cast<ssize_t>(r.fill.size())) { patch_ok = false; break; }
    }
    if (patch_ok && !append_bytes.empty()) {
        if (::pwrite(wfd, append_bytes.data(), append_bytes.size(), static_cast<off_t>(array_close)) != static_cast<ssize_t>(append_bytes.size())) patch_ok = false;
        if (patch_ok && ::ftruncate(wfd, static_cast<off_t>(array_close + append_bytes.size())) != 0) patch_ok = false;
    }
    if (patch_ok && ::fsync(wfd) != 0 && errno != EINVAL && errno != EROFS) patch_ok = false;
    ::close(wfd);
    if (!patch_ok) {
        // Roll back immediately from the in-memory backup. Keep the WAL when
        // rollback itself fails so the next open can retry recovery.
        if (restore_json_ranges(json_path, json_size, backups)) {
            std::error_code ec; fs::remove(root / ".nift/public/tracking-wal.bin", ec);
            (void)sync_parent_directory(root / ".nift/public/tracking-wal.bin");
        }
        return false;
    }
    test_tracking_crash("after-json");
    const SourceStamp new_stamp = source_stamp_of(json_path);
    if (!new_stamp.valid) {
        if (restore_json_ranges(json_path, json_size, backups)) {
            std::error_code ec; fs::remove(root / ".nift/public/tracking-wal.bin", ec);
            (void)sync_parent_directory(root / ".nift/public/tracking-wal.bin");
        }
        return false;
    }
    h.head_size = new_stamp.size;
    h.head_mtime_sec = new_stamp.mtime_seconds; h.head_mtime_ns = new_stamp.mtime_nanoseconds;
    h.head_ctime_sec = new_stamp.ctime_seconds; h.head_ctime_ns = new_stamp.ctime_nanoseconds;
    final_overlay.assign(kOverlayHeaderSize, '\0');
    put_header(final_overlay, h);
    final_overlay += new_payload;
    const fs::path tmp = root / ".nift/public/tracked-overlay.bin.tmp";
    auto rollback_after_json = [&]() {
        if (restore_json_ranges(json_path, json_size, backups)) {
            std::error_code rollback_ec;
            fs::remove(root / ".nift/public/tracking-wal.bin", rollback_ec);
            (void)sync_parent_directory(root / ".nift/public/tracking-wal.bin");
        }
    };
    if (!filesystem::write_file(tmp, final_overlay)) {
        rollback_after_json();
        return false;
    }
    std::error_code ec; fs::rename(tmp, overlay_path, ec);
    if (ec) {
        fs::remove(tmp, ec);
        rollback_after_json();
        return false;
    }
    if (!sync_file_durable(overlay_path) || !sync_parent_directory(overlay_path)) {
        fs::remove(overlay_path, ec);
        (void)sync_parent_directory(overlay_path);
        rollback_after_json();
        return false;
    }
    test_tracking_crash("after-overlay");
    ec.clear(); fs::remove(root / ".nift/public/tracking-wal.bin", ec);
    if (ec) return false;
    (void)sync_parent_directory(root / ".nift/public/tracking-wal.bin");
    return true;
#else
    (void)root; (void)config; (void)mutations; (void)error; if (unsupported) *unsupported = true; return false;
#endif
}

bool write_tracking_document(const fs::path& root, const std::string& contents, std::string* error) {
#ifndef _WIN32
    if (!recover_tracking_transaction(root)) {
        if (error) *error = "could not recover interrupted tracking mutation";
        return false;
    }
#endif
    TrackingLock lock;
    if (!lock.acquire(root, true, true)) {
        if (error) *error = "could not acquire tracking mutation lock";
        return false;
    }
    struct HeldFlag { bool previous; ~HeldFlag() { tracking_mutation_lock_held = previous; } } held{tracking_mutation_lock_held};
    tracking_mutation_lock_held = true;
    const bool ok = write_tracking_json_durable(root, contents);
    if (ok) clear_tracking_overlay(root);
    return ok;
}

bool load_tracking(const fs::path& root, const Config& config, std::vector<TrackedInfo>& tracked, std::string& error, std::string* pending_sidecar_cache) {
    static const std::vector<std::string> hook_keys = {"pre build","post build","pre build -all","post build -all","pre build --auto","post build --auto","pre build --repair","post build --repair"};
    const fs::path path = root / ".nift/tracked.json";
    // A root without .nift/tracked.json lacks the relevant project state; it is
    // not a Nift project (the historical ~/.nift global config dir has only
    // config.json and must not be treated as a project).
    if (!filesystem::path_exists(path)) {
        error = "not a Nift project";
        return false;
    }
    if (!recover_tracking_transaction(root)) {
        error = "could not recover interrupted tracking mutation";
        return false;
    }
    TrackingLock tracking_read_lock;
    if (!tracking_mutation_lock_held) (void)tracking_read_lock.acquire(root, false, true);

    tracked.clear();
#ifndef _WIN32
    if (!tracked_full_validation_forced() && try_load_tracking_overlay(root, config, tracked)) return true;
    {
        std::error_code overlay_ec;
        if (fs::exists(root / ".nift/public/tracked-overlay.bin", overlay_ec))
            fs::remove(root / ".nift/public/tracked-overlay.bin", overlay_ec);
    }
#endif
#ifndef _WIN32
    std::string fast_content_dir, fast_output_dir;
    bool fast_dirs = simple_dir_string(config.content_dir, fast_content_dir) &&
                     simple_dir_string(config.output_dir, fast_output_dir);
#else
    bool fast_dirs = false;
    std::string fast_content_dir, fast_output_dir;
#endif
    std::error_code size_ec;
    const std::uintmax_t raw_size = fs::file_size(path, size_ec);
    std::uint64_t source_size = size_ec ? 0 : static_cast<std::uint64_t>(raw_size);
    const std::uint64_t config_hash = tracked_config_hash(config);
    const SourceStamp stamp_before = source_stamp_of(path);
    bool cache_used = false;
    std::uint32_t loaded_cache_version = 0;
    std::string source;
    std::uint64_t source_hash = 0;
    std::uint64_t source_digest = 0;
    const std::uint64_t compact_min_size = static_cast<std::uint64_t>(large_project_threshold()) * 80;
#ifndef _WIN32
    // For compact-cache-eligible projects stream the hash so a valid cache
    // avoids retaining the whole (often 100+ MB) tracked.json buffer. Small
    // projects keep the historical single read and hash in memory.
    if (fast_dirs && source_size >= compact_min_size) {
        // Reject a cache whose source changed before or during validation: the
        // source stamp must be stable across the whole cache load so tracked
        // state cannot mix two source versions.
        const bool stable_before = same_source_stamp(stamp_before, source_stamp_of(path));
        // V5 caches validate the source with the fast full-content digest.
        if (stable_before &&
            try_load_tracked_cache(root, config, tracked, 0, config_hash, source_size, fast_content_dir, &loaded_cache_version, &path)) {
            if (same_source_stamp(stamp_before, source_stamp_of(path))) cache_used = true;
            else tracked.clear();
        }
        if (!cache_used) {
            // V2 caches (and legacy upgrade path) still match the historical
            // source hash.
            source_hash = filesystem::hash_path_streamed(path);
            if (stable_before && same_source_stamp(stamp_before, source_stamp_of(path)) &&
                try_load_tracked_cache(root, config, tracked, source_hash, config_hash, source_size, fast_content_dir, &loaded_cache_version)) {
                if (same_source_stamp(stamp_before, source_stamp_of(path))) cache_used = true;
                else tracked.clear();
            }
        }
    }
#endif
    if (!cache_used) {
        source = filesystem::read_file(path);
        if (source_size < compact_min_size) {
            source_size = source.size();
            source_hash = filesystem::hash_bytes(source);
        } else if (source_hash == 0) {
            source_hash = filesystem::hash_bytes(source);
        }
        source_digest = source_digest_from_bytes(source.data(), source.size());
    }
    // Most tracked records are around 100-200 bytes on disk. Reserving from the
    // source size avoids repeated vector growth without requiring a first parse.
    tracked.reserve(std::max<std::size_t>(8, source_size / 160));
    bool entries_valid = true;
    std::string entry_error;
    std::string parse_error;
    bool parsed = cache_used;
#ifndef _WIN32
    if (!cache_used && fast_dirs) {
        std::vector<TrackedInfo> fast_tracked;
        if (source_size >= large_project_threshold() * 80) {
            std::vector<std::string_view> elements;
            elements.reserve(std::max<std::size_t>(8, source.size() / 140));
            if (split_simple_tracked_elements(source, elements)) {
                fast_tracked.resize(elements.size());
                const std::size_t threads = std::max<std::size_t>(1, std::min<std::size_t>(std::thread::hardware_concurrency(), 8));
                std::vector<std::thread> workers;
                workers.reserve(threads);
                std::atomic<bool> ok{true};
                for (std::size_t t = 0; t < threads; ++t) {
                    workers.emplace_back([&, t] {
                        for (std::size_t i = t; i < elements.size(); i += threads) {
                            if (!ok.load(std::memory_order_relaxed)) return;
                            SimpleTrackedParser parser(elements[i]);
                            if (!parser.parse_single(root, config, fast_tracked[i], fast_content_dir, fast_output_dir, true)) {
                                ok.store(false, std::memory_order_relaxed);
                                return;
                            }
                        }
                    });
                }
                for (auto& worker : workers) worker.join();
                if (ok.load()) { tracked = std::move(fast_tracked); parsed = true; }
                else fast_tracked.clear();
            }
        }
        if (!parsed) {
            SimpleTrackedParser fast(source);
            if (fast.parse(root, config, fast_tracked, fast_content_dir, fast_output_dir, true)) {
                tracked = std::move(fast_tracked);
                parsed = true;
            }
        }
    }
#endif
    if (!cache_used && !parsed) parsed = json::Document::for_each_array_item(
        source, "tracked",
        [&](json::Document&& entry) {
            if (!entry.is_object() || !entry.has("name") || !entry["name"].is_string() ||
                !entry.has("title") || !entry["title"].is_string() ||
                (entry.has("template") && !entry["template"].is_string())) {
                entries_valid = false;
                entry_error = "every tracked entry must be an object with string name/title fields and an optional string template field";
                return false;
            }

            TrackedInfo info{
                std::move(entry["name"].string),
                std::move(entry["title"].string),
                entry.has("template") ? std::move(entry["template"].string) : std::string{},
                {}
            };
            if (entry.has("type")) { if(!entry["type"].is_string()){entries_valid=false;entry_error="tracked type must be a string";return false;} info.type_mut()=entry["type"].string; }
            if (entry.has("frontmatter")) { if(!entry["frontmatter"].is_string()){entries_valid=false;entry_error="tracked frontmatter must be a string";return false;} info.frontmatter_mut()=entry["frontmatter"].string; }
            for (const auto& key : hook_keys) if (entry.has(key)) { if(!entry[key].is_string()||entry[key].string.empty()){entries_valid=false;entry_error="tracked build hook '"+key+"' must be a non-empty .f path string";return false;} info.build_hooks_mut()[key]=entry[key].string; }
            if(entry.object.size()>3 || (entry.object.size()==3 && !entry.has("template"))) {
            for (const auto& key : {"pre-build", "build", "post-build"}) if (entry.has(key)) {
                if (!entry[key].is_string() || entry[key].string.empty() || entry[key].string.find('\0') != std::string::npos || fs::path(entry[key].string).extension() != ".f") { entries_valid=false; entry_error="tracked '"+info.name+"': "+key+" must be a non-empty .f path string"; return false; }
                info.build_hooks_mut()[key]=entry[key].string;
            }
            for(const auto& phase:{"pre","post"})if(info.build_hooks_value().count(std::string(phase)+"-build")&&info.build_hooks_value().count(std::string(phase)+" build")){entries_valid=false;entry_error="tracked '"+info.name+"': configure only one generic "+phase+" build hook";return false;}
            if (entry.has("depends")) {
                if (!entry["depends"].is_array()) { entries_valid=false; entry_error="tracked '"+info.name+"': depends must be an array of tracked names"; return false; }
                std::unordered_set<std::string> names;
                for (const auto& value : entry["depends"].array) {
                    if (!value.is_string() || !valid_tracked_name(value.string) || !names.insert(value.string).second || value.string==info.name) { entries_valid=false; entry_error="tracked '"+info.name+"': invalid, duplicate or self dependency"; return false; }
                    info.mutable_pipeline().depends.push_back(value.string);
                }
            }
            }
            if (entry.has("content-ext")) {
                if (!entry["content-ext"].is_string()) {
                    entries_valid = false;
                    entry_error = "tracked content-ext must be a string";
                    return false;
                }
                info.content_ext_mut() = std::move(entry["content-ext"].string);
            }
            if (entry.has("output-ext")) {
                if (!entry["output-ext"].is_string()) {
                    entries_valid = false;
                    entry_error = "tracked output-ext must be a string";
                    return false;
                }
                info.output_ext_mut() = std::move(entry["output-ext"].string);
            }
            if (entry.has("minify")) {
                if (!entry["minify"].is_bool()) {
                    entries_valid = false;
                    entry_error = "tracked minify override must be a boolean";
                    return false;
                }
                info.minify_mut() = entry["minify"].boolean;
            }
            if (entry.has("paginate")) {
                const auto& paginate = entry["paginate"];
                if (!paginate.is_object() || !paginate.has("items-per-page") ||
                    !paginate["items-per-page"].is_number() ||
                    !std::isfinite(paginate["items-per-page"].num) ||
                    std::floor(paginate["items-per-page"].num) != paginate["items-per-page"].num ||
                    paginate["items-per-page"].num < 1) {
                    entries_valid = false;
                    entry_error = "tracked paginate must be an object with positive integer items-per-page";
                    return false;
                }
                PaginationConfig pagination;
                pagination.items_per_page = static_cast<std::size_t>(paginate["items-per-page"].num);
                if (paginate.has("template")) {
                    if (!paginate["template"].is_string()) {
                        entries_valid = false;
                        entry_error = "paginate template must be a string";
                        return false;
                    }
                    pagination.template_path = paginate["template"].string;
                }
                if (paginate.has("separator")) {
                    if (!paginate["separator"].is_string()) {
                        entries_valid = false;
                        entry_error = "paginate separator must be a string";
                        return false;
                    }
                    pagination.separator_path = paginate["separator"].string;
                }
                info.paginate_mut() = std::move(pagination);
            }
            if (!valid_tracked_name(info.name)) {
                entries_valid = false;
                entry_error = "tracked names must be project-relative and cannot contain '..' path components";
                return false;
            }
            if ((!info.content_ext_value().empty() && !filesystem::valid_extension(info.content_ext_value())) ||
                (!info.output_ext_value().empty() && !filesystem::valid_extension(info.output_ext_value()))) {
                entries_valid = false;
                entry_error = "tracked content-ext/output-ext overrides must begin with '.' and cannot contain path separators";
                return false;
            }

            bool template_conflict = false;
#ifndef _WIN32
            if (fast_dirs && simple_tracked_name(info.name) && simple_relative_string(info.template_path)) {
                const std::string name = mapped_name(info);
                const std::string content_rel = fast_content_dir + name + (info.content_ext_value().empty() ? config.content_ext : info.content_ext_value());
                const std::string output_rel = fast_output_dir + name + (info.output_ext_value().empty() ? config.output_ext : info.output_ext_value());
                template_conflict = content_rel == info.template_path || output_rel == info.template_path;
            } else
#endif
            {
                const fs::path derived_content = content_path_of(root, config, info).lexically_normal();
                const fs::path derived_output = output_path_of(root, config, info).lexically_normal();
                const fs::path template_path = (root / info.template_path).lexically_normal();
                template_conflict = !info.template_path.empty() &&
                    (derived_content == template_path || derived_output == template_path);
            }
            if (template_conflict) {
                entries_valid = false;
                entry_error = "tracked template path cannot be the same as its content or output path";
                return false;
            }
            tracked.emplace_back(std::move(info));
            return true;
        }, parse_error);

    if (cache_used) {
        for (std::size_t i = 0; i < tracked.size(); ++i) tracked[i].order = i;
        source.clear(); source.shrink_to_fit();
        const SourceStamp stamp_after = source_stamp_of(path);
        if ((loaded_cache_version == kTrackedCacheVersionV2 || loaded_cache_version == kTrackedCacheVersionV5) && same_source_stamp(stamp_before, stamp_after)) {
            if (source_hash == 0) source_hash = filesystem::hash_path_streamed(path);
            source_digest = source_digest_from_file(path, source_size);
            const SourceStamp digest_after = source_stamp_of(path);
            if (source_hash != 0 && source_digest != 0 && same_source_stamp(stamp_before, digest_after))
                (void)write_tracked_cache(root, source_size, source_hash, config_hash, tracked, stamp_before, source_digest);
        }
        (void)ensure_tracking_index(root, config, tracked);
        return true;
    }
    if (!parsed || !entries_valid) {
        const std::string details = entries_valid ? parse_error : entry_error;
        error = "invalid tracked.json" + (details.empty() ? "" : " (" + details + ")");
        tracked.clear();
        return false;
    }

#ifndef _WIN32
    if (fast_dirs) {
        for (const auto& info : tracked) {
            if (!simple_tracked_name(info.name)) { fast_dirs = false; break; }
        }
    }
#endif
    // Parsing no longer needs the tracked.json source. Release it before the
    // uniqueness/path pass so the source buffer does not overlap the largest
    // temporary validation allocation.
    source.clear();
    source.shrink_to_fit();

    // Uniqueness: no duplicate tracked names, no two entries resolving to the
    // same content path, no two entries resolving to the same output path.
    {
        std::vector<const std::string*> names;
        names.reserve(tracked.size());
        for (const auto& info : tracked) names.push_back(&info.name);
        std::sort(names.begin(), names.end(),
                  [](const std::string* a, const std::string* b) { return *a < *b; });
        for (std::size_t i = 1; i < names.size(); ++i) {
            if (*names[i - 1] == *names[i]) {
                error = "invalid tracked.json (duplicate tracked name '" + *names[i] + "')";
                tracked.clear();
                return false;
            }
        }
    }

    std::unordered_map<std::string, std::unordered_set<std::string>> sidecars;
    {
        std::vector<std::string> paths;
        paths.reserve(tracked.size());
#ifndef _WIN32
        if (fast_dirs) {
            for (const auto& info : tracked) {
                const std::string name = mapped_name(info);
                paths.push_back(fast_content_dir + name + (info.content_ext_value().empty() ? config.content_ext : info.content_ext_value()));
            }
        } else
#endif
        for (const auto& info : tracked)
            paths.push_back(content_path_of(root, config, info).lexically_normal().generic_string());
        std::sort(paths.begin(), paths.end());
        if (std::adjacent_find(paths.begin(), paths.end()) != paths.end()) {
            error = "invalid tracked.json (tracked entries resolve to the same content or output path)";
            tracked.clear();
            return false;
        }

        std::unordered_set<std::string_view> parents;
        for(const auto& path:paths){const auto slash=path.find_last_of('/');parents.insert(slash==std::string::npos?std::string_view("."):std::string_view(path).substr(0,slash));}
        // Sidecar discovery scans one directory per tracked parent. On large
        // projects with hundreds of thousands of content directories this is
        // the dominant project-open syscall cost; scan parents in parallel
        // (read-only) with per-thread maps and merge. Small projects keep the
        // simple sequential path. A derived directory-mtime cache avoids
        // re-reading unchanged directories; any mtime change or corrupt/missing
        // cache rescans and rewrites the cache.
        std::vector<std::string> parent_list;
        parent_list.reserve(parents.size());
        for (const auto parent : parents) parent_list.emplace_back(parent);
        parents.clear();
        struct SidecarCacheEntry { std::int64_t sec = 0; std::uint32_t nsec = 0; std::vector<std::string> names; };
        std::unordered_map<std::string, SidecarCacheEntry> sidecar_cache;
        bool sidecar_cache_loaded = false;
        std::atomic<bool> sidecar_cache_dirty{false};
        // Small projects scan in microseconds; reading/writing a cache file
        // would add syscalls and derived state for no benefit. Large projects
        // with many content directories use the persistent cache.
        const bool use_sidecar_cache = fast_dirs && (parent_list.size() >= 64 || tracked.size() >= large_project_threshold());
#ifndef _WIN32
        if (use_sidecar_cache) {
            auto bytes = filesystem::read_file_checked(root / ".nift/public/sidecar-cache.bin");
            if (bytes) {
                auto read32 = [&](std::size_t& pos, std::uint32_t& value) -> bool {
                    if (pos + 4 > bytes->size()) return false;
                    value = 0;
                    for (int i = 0; i < 4; ++i) value |= static_cast<std::uint32_t>(static_cast<unsigned char>((*bytes)[pos++])) << (8 * i);
                    return true;
                };
                auto read64 = [&](std::size_t& pos, std::uint64_t& value) -> bool {
                    std::uint32_t lo = 0, hi = 0;
                    if (!read32(pos, lo) || !read32(pos, hi)) return false;
                    value = static_cast<std::uint64_t>(lo) | (static_cast<std::uint64_t>(hi) << 32);
                    return true;
                };
                std::size_t pos = 0;
                if (bytes->size() >= 12 && bytes->compare(0, 8, "NIFTS1\0\0", 8) == 0) {
                    pos = 8;
                    std::uint32_t version = 0, count = 0;
                    if (read32(pos, version) && read32(pos, count) && version == 1 && count < 10000000) {
                        sidecar_cache_loaded = true;
                        sidecar_cache.reserve(count * 2);
                        for (std::uint32_t i = 0; i < count && sidecar_cache_loaded; ++i) {
                            std::uint32_t path_len = 0;
                            if (!read32(pos, path_len) || !path_len || path_len > 65536 || pos + path_len > bytes->size()) { sidecar_cache_loaded = false; break; }
                            std::string parent(bytes->data() + pos, path_len); pos += path_len;
                            std::uint64_t sec = 0; std::uint32_t nsec = 0, names = 0;
                            if (!read64(pos, sec) || !read32(pos, nsec) || !read32(pos, names) || names > 10000) { sidecar_cache_loaded = false; break; }
                            SidecarCacheEntry entry;
                            entry.sec = static_cast<std::int64_t>(sec); entry.nsec = nsec;
                            for (std::uint32_t j = 0; j < names; ++j) {
                                std::uint32_t len = 0;
                                if (!read32(pos, len) || !len || len > 4096 || pos + len > bytes->size()) { sidecar_cache_loaded = false; break; }
                                entry.names.emplace_back(bytes->data() + pos, len); pos += len;
                            }
                            if (!sidecar_cache_loaded) break;
                            sidecar_cache.emplace(std::move(parent), std::move(entry));
                        }
                        if (pos != bytes->size()) sidecar_cache_loaded = false;
                    }
                }
                if (!sidecar_cache_loaded) sidecar_cache.clear();
            }
        }
#endif
        auto scan_parent = [&](const std::string& parent, std::unordered_map<std::string, std::unordered_set<std::string>>& out) -> bool {
            auto collect = [&](std::string_view filename) {
                if (filename.size() < 2 || filename.substr(filename.size() - 2) != ".f") return;
                bool match = false;
                for (const auto suffix : {".build.f", ".pre-build.f", ".post-build.f", "-pre-build.f", "-post-build.f"}) {
                    const std::string_view ending(suffix);
                    if (filename.size() >= ending.size() && filename.substr(filename.size() - ending.size()) == ending) { match = true; break; }
                }
                if (match) out[parent].emplace(filename);
            };
#ifdef _WIN32
            const auto pattern = (fs::path(parent) / "*.f").native();
            WIN32_FIND_DATAW data;
            const HANDLE handle = FindFirstFileW(pattern.c_str(), &data);
            if (handle != INVALID_HANDLE_VALUE) {
                struct CloseFind { HANDLE value; ~CloseFind() { FindClose(value); } } close{handle};
                do { collect(fs::path(data.cFileName).generic_u8string()); } while (FindNextFileW(handle, &data));
                return true;
            }
            return false;
#else
            // Fast paths store project-relative parent keys; resolve them against
            // the project root so invocation from a subdirectory still works.
            std::string scan_path;
            if (fast_dirs && !parent.empty() && parent.front() != '/') {
                scan_path = root.native();
                if (scan_path.empty() || scan_path.back() != '/') scan_path.push_back('/');
                scan_path += parent;
            } else scan_path = parent;
            // Names only: ordinary content must not allocate fs::path per entry.
            using Directory = std::unique_ptr<DIR, int(*)(DIR*)>;
            Directory directory(opendir(scan_path.c_str()), closedir);
            if (!directory) return false;
            while (const auto* entry = readdir(directory.get())) collect(entry->d_name);
            return true;
#endif
        };
        const std::size_t thread_count = parent_list.size() < 64
            ? 1 : std::min<std::size_t>(std::max(1u, std::thread::hardware_concurrency()), parent_list.size());
        auto process_parents = [&](std::size_t begin, std::size_t stride,
                                   std::unordered_map<std::string, std::unordered_set<std::string>>& out,
                                   std::vector<std::pair<std::string, SidecarCacheEntry>>& updates) {
            (void)updates;
            for (std::size_t index = begin; index < parent_list.size(); index += stride) {
                const std::string& parent = parent_list[index];
                if (!fast_dirs) { scan_parent(parent, out); continue; }
#ifndef _WIN32
                const std::string scan_path = (parent.empty() || parent.front() == '/')
                    ? parent : (root.native().empty() ? parent : (root.native().back() == '/' ? root.native() + parent : root.native() + "/" + parent));
                struct stat st{};
                if (::stat(scan_path.c_str(), &st) != 0) { scan_parent(parent, out); continue; }
                std::int64_t sec = 0; std::uint32_t nsec = 0;
#ifdef __APPLE__
                sec = st.st_mtimespec.tv_sec; nsec = static_cast<std::uint32_t>(st.st_mtimespec.tv_nsec);
#else
                sec = st.st_mtim.tv_sec; nsec = static_cast<std::uint32_t>(st.st_mtim.tv_nsec);
#endif
                const auto cached = sidecar_cache.find(parent);
                if (sidecar_cache_loaded && cached != sidecar_cache.end() &&
                    cached->second.sec == sec && cached->second.nsec == nsec) {
                    if (!cached->second.names.empty()) {
                        auto& destination = out[parent];
                        destination.insert(cached->second.names.begin(), cached->second.names.end());
                    }
                    continue;
                }
                if (!scan_parent(parent, out)) continue;
                sidecar_cache_dirty.store(true, std::memory_order_relaxed);
                SidecarCacheEntry entry; entry.sec = sec; entry.nsec = nsec;
                const auto found = out.find(parent);
                if (found != out.end()) entry.names.assign(found->second.begin(), found->second.end());
                updates.emplace_back(parent, std::move(entry));
#else
                scan_parent(parent, out);
#endif
            }
        };
        if (thread_count == 1) {
            std::vector<std::pair<std::string, SidecarCacheEntry>> updates;
            process_parents(0, 1, sidecars, updates);
            for (auto& [parent, entry] : updates) sidecar_cache[parent] = std::move(entry);
        } else {
            std::vector<std::unordered_map<std::string, std::unordered_set<std::string>>> partial(thread_count);
            std::vector<std::vector<std::pair<std::string, SidecarCacheEntry>>> update_lists(thread_count);
            std::vector<std::thread> workers;
            workers.reserve(thread_count);
            for (std::size_t t = 0; t < thread_count; ++t) {
                workers.emplace_back([&, t] {
                    process_parents(t, thread_count, partial[t], update_lists[t]);
                });
            }
            for (auto& worker : workers) worker.join();
            for (auto& part : partial)
                for (auto& [parent, names] : part) {
                    auto& destination = sidecars[parent];
                    destination.insert(names.begin(), names.end());
                }
            for (auto& list : update_lists)
                for (auto& [parent, entry] : list) sidecar_cache[parent] = std::move(entry);
        }
        if (pending_sidecar_cache && use_sidecar_cache && (sidecar_cache_dirty.load(std::memory_order_relaxed) || !sidecar_cache_loaded)) {
            std::string out;
            out.append("NIFTS1\0\0", 8);
            auto put32 = [&](std::uint32_t v) { for (int i = 0; i < 4; ++i) out.push_back(static_cast<char>(v >> (8 * i))); };
            auto put64 = [&](std::uint64_t v) { put32(static_cast<std::uint32_t>(v)); put32(static_cast<std::uint32_t>(v >> 32)); };
            put32(1);
            put32(static_cast<std::uint32_t>(parent_list.size()));
            for (const auto& parent : parent_list) {
                const auto it = sidecar_cache.find(parent);
                const SidecarCacheEntry* entry = it == sidecar_cache.end() ? nullptr : &it->second;
                put32(static_cast<std::uint32_t>(parent.size())); out.append(parent);
                put64(entry ? static_cast<std::uint64_t>(entry->sec) : 0);
                put32(entry ? entry->nsec : 0);
                put32(entry ? static_cast<std::uint32_t>(entry->names.size()) : 0);
                if (entry) for (const auto& name : entry->names) { put32(static_cast<std::uint32_t>(name.size())); out.append(name); }
            }
            *pending_sidecar_cache = std::move(out);
        }
        parent_list.clear();
        paths.clear();
#ifndef _WIN32
        if (fast_dirs) {
            for (const auto& info : tracked) {
                const std::string name = mapped_name(info);
                paths.push_back(fast_output_dir + name + (info.output_ext_value().empty() ? config.output_ext : info.output_ext_value()));
            }
        } else
#endif
        for (const auto& info : tracked)
            paths.push_back(output_path_of(root, config, info).lexically_normal().generic_string());
        std::sort(paths.begin(), paths.end());
        if (std::adjacent_find(paths.begin(), paths.end()) != paths.end()) {
            error = "invalid tracked.json (tracked entries resolve to the same content or output path)";
            tracked.clear();
            return false;
        }
    }

    if(!sidecars.empty()) for (auto& info : tracked) {
        std::string parent_key;
        std::string stem;
        std::string parent_prefix;
        bool fast_parent = false;
#ifndef _WIN32
        if (fast_dirs) {
            const std::string name = mapped_name(info);
            const std::string extension = info.content_ext_value().empty() ? config.content_ext : info.content_ext_value();
            const std::string relative = fast_content_dir + name + extension;
            const std::size_t slash = relative.find_last_of('/');
            parent_key = slash == std::string::npos ? "." : relative.substr(0, slash);
            const std::size_t filename_start = slash == std::string::npos ? 0 : slash + 1;
            std::string filename = relative.substr(filename_start);
            if (filename.size() >= extension.size() && filename.compare(filename.size() - extension.size(), extension.size(), extension) == 0)
                filename.resize(filename.size() - extension.size());
            stem = filename;
            parent_prefix = parent_key == "." ? std::string{} : parent_key + "/";
            fast_parent = true;
        }
#endif
        fs::path parent;
        if (!fast_parent) {
            const auto content = content_path_of(root, config, info).lexically_normal();
            parent = content.parent_path();
            parent_key = parent.empty() ? std::string(".") : parent.generic_string();
            stem = content.stem().generic_string();
        }
        const auto it=sidecars.find(parent_key);
        if(it==sidecars.end())continue;
        for (const auto& phase : {"pre-build", "build", "post-build"}) {
            // Existing explicit space-separated generic hooks take precedence too.
            const std::string legacy_key = std::string(phase)=="pre-build" ? "pre build" : "post build";
            if (info.build_hooks_value().count(phase) || (std::string(phase)!="build" && info.build_hooks_value().count(legacy_key))) continue;
            const std::string canonical=stem+"."+phase+".f";
            const std::string legacy=stem+"-"+phase+".f";
            if (it->second.count(canonical) && it->second.count(legacy) && std::string(phase)!="build") {error="tracked '"+info.name+"': both dotted and deprecated sidecars exist; remove or explicitly select one";return false;}
            if (it->second.count(canonical)) info.mutable_pipeline().discovered_hooks[phase]=fast_parent ? parent_prefix+canonical : (parent/canonical).lexically_relative(root).generic_string();
            else if (std::string(phase)!="build" && it->second.count(legacy)) info.mutable_pipeline().discovered_hooks[phase]=fast_parent ? parent_prefix+legacy : (parent/legacy).lexically_relative(root).generic_string();
        }
    }
    // Validation is linear and iterative: long chains cannot exhaust the C++ stack.
    bool any=false; for(const auto& info:tracked) any=any||!info.pipeline().depends.empty();
    if (any) {
        std::unordered_map<std::string,std::size_t> names; names.reserve(tracked.size());
        for(std::size_t i=0;i<tracked.size();++i) names.emplace(tracked[i].name,i);
        std::vector<unsigned char> color(tracked.size(),0);
        std::vector<std::pair<std::size_t,std::size_t>> stack;
        for(std::size_t start=0;start<tracked.size();++start) {
            if(color[start]) continue;
            color[start]=1; stack.emplace_back(start,0);
            while(!stack.empty()) {
                auto& frame=stack.back(); const auto& deps=tracked[frame.first].pipeline().depends;
                if(frame.second==deps.size()) {color[frame.first]=2;stack.pop_back();continue;}
                const auto& name=deps[frame.second++]; auto found=names.find(name);
                if(found==names.end()){error="tracked '"+tracked[frame.first].name+"': unknown prerequisite '"+name+"'";return false;}
                const auto next=found->second;
                if(color[next]==1){error="tracked dependency cycle: ";bool show=false;for(const auto& f:stack){show=show||f.first==next;if(show)error+=tracked[f.first].name+" -> ";}error+=tracked[next].name;return false;}
                if(!color[next]) {color[next]=1;stack.emplace_back(next,0);}
            }
        }
    }
    for (std::size_t i = 0; i < tracked.size(); ++i) tracked[i].order = i;
    if (fast_dirs) {
        bool cacheable = true;
        for (const auto& info : tracked) if (!tracked_entry_cacheable(info)) { cacheable = false; break; }
        const SourceStamp stamp_after = source_stamp_of(path);
        if (cacheable && source_digest != 0 && (!stamp_before.valid || same_source_stamp(stamp_before, stamp_after))) {
            if (write_tracked_cache(root, source_size, source_hash, config_hash, tracked, stamp_before, source_digest))
                (void)ensure_tracking_index(root, config, tracked);
        }
    }
    return true;
}


#ifndef _WIN32
static bool load_tracked_targets_batch_impl(const fs::path& root, const Config& config,
                                            const std::vector<std::string>& requested_names,
                                            std::vector<TrackedInfo>& entries,
                                            std::vector<unsigned char>& found_flags,
                                            std::size_t& total_count, std::string& error,
                                            const OverlayState* preloaded_overlay) {
    (void)error;
    entries.assign(requested_names.size(), TrackedInfo{});
    found_flags.assign(requested_names.size(), 0);
    total_count = 0;
    std::string fast_content_dir, fast_output_dir;
    if (!simple_dir_string(config.content_dir, fast_content_dir) ||
        !simple_dir_string(config.output_dir, fast_output_dir)) return false;
    if (!recover_tracking_transaction(root)) return false;
    TrackingLock tracking_read_lock;
    if (!tracking_mutation_lock_held) (void)tracking_read_lock.acquire(root, false, true);
    const fs::path source_path = root / ".nift/tracked.json";
    const SourceStamp current_stamp = source_stamp_of(source_path);
    if (!current_stamp.valid) return false;
    OverlayState local_overlay;
    const OverlayState* overlay_ptr = preloaded_overlay;
    SourceStamp stamp = current_stamp;
    bool has_overlay = false;
    if (overlay_ptr) {
        if (!head_stamp_matches(overlay_ptr->header, current_stamp)) return false;
        stamp = SourceStamp{overlay_ptr->header.base_source_size,
                            static_cast<std::int64_t>(overlay_ptr->header.base_mtime_sec),
                            overlay_ptr->header.base_mtime_ns,
                            static_cast<std::int64_t>(overlay_ptr->header.base_ctime_sec),
                            overlay_ptr->header.base_ctime_ns, true};
        has_overlay = true;
    } else if (read_overlay_state(root, local_overlay)) {
        overlay_ptr = &local_overlay;
        if (!head_stamp_matches(overlay_ptr->header, current_stamp)) return false;
        stamp = SourceStamp{overlay_ptr->header.base_source_size,
                            static_cast<std::int64_t>(overlay_ptr->header.base_mtime_sec),
                            overlay_ptr->header.base_mtime_ns,
                            static_cast<std::int64_t>(overlay_ptr->header.base_ctime_sec),
                            overlay_ptr->header.base_ctime_ns, true};
        has_overlay = true;
    }
    const fs::path cache_path = root / ".nift/public/tracked-cache.bin";
    int fd;
    do fd = ::open(cache_path.c_str(), O_RDONLY | O_CLOEXEC);
    while (fd < 0 && errno == EINTR);
    if (fd < 0) return false;
    struct stat st{};
    if (::fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) ||
        st.st_size < static_cast<off_t>(kTrackedCacheV3HeaderSize)) { ::close(fd); return false; }
    const std::uint64_t file_size = static_cast<std::uint64_t>(st.st_size);
    std::array<unsigned char, kTrackedCacheV3HeaderSize> header{};
    std::size_t header_read = 0;
    while (header_read < header.size()) {
        const ssize_t n = ::pread(fd, header.data() + header_read, header.size() - header_read, static_cast<off_t>(header_read));
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) { ::close(fd); return false; }
        header_read += static_cast<std::size_t>(n);
    }
    if (std::memcmp(header.data(), kTrackedCacheMagic, 16) != 0) { ::close(fd); return false; }
    auto get32 = [&](std::size_t at) { std::uint32_t v = 0; std::memcpy(&v, header.data() + at, 4); return v; };
    auto get64 = [&](std::size_t at) { std::uint64_t v = 0; std::memcpy(&v, header.data() + at, 8); return v; };
    auto geti64 = [&](std::size_t at) { std::int64_t v = 0; std::memcpy(&v, header.data() + at, 8); return v; };
    const std::uint32_t cache_version = get32(16);
    if (cache_version != kTrackedCacheVersionV5 && cache_version != kTrackedCacheVersionV6) { ::close(fd); return false; }
    const bool legacy_v5 = cache_version == kTrackedCacheVersionV5;
    const std::uint64_t stored_source_hash = get64(24);
    const std::uint64_t stored_config_hash = get64(32);
    const std::uint64_t stored_size = get64(40);
    const std::uint32_t count = get32(48);
    const std::uint32_t template_count = get32(52);
    const std::uint64_t stored_source_digest = get64(120);
    const std::uint64_t cache_generation_ns =
        (static_cast<std::uint64_t>(get32(92)) << 32) | static_cast<std::uint64_t>(get32(76));
    if (cache_generation_ns > current_unix_ns() + 86400000000000ull) { ::close(fd); return false; }
    if (stored_config_hash != tracked_config_hash(config) ||
        stored_size != stamp.size || count < large_project_threshold() || count > (1u << 27) ||
        (has_overlay && (stored_source_hash != overlay_ptr->header.base_source_hash || count != overlay_ptr->header.base_count)) ||
        template_count > (1u << 20) ||
        geti64(64) != stamp.mtime_seconds || get32(72) != stamp.mtime_nanoseconds ||
        geti64(80) != stamp.ctime_seconds || get32(88) != stamp.ctime_nanoseconds ||
        (stamp.mtime_nanoseconds == 0 && stamp.ctime_nanoseconds == 0)) {
        ::close(fd); return false;
    }
    if (stored_source_digest == 0) { ::close(fd); return false; }
    const bool force_full_validation = tracked_full_validation_forced();
    if (force_full_validation && has_overlay) return false;
    const bool stats_enabled = [] {
        const char* value = std::getenv("NIFT_TRACKED_STATS");
        return value && *value && std::string(value) != "0";
    }();
    const std::uint64_t source_latest_ns = stamp_latest_ns(stamp);
    bool metadata_settled = has_overlay;
    if (!metadata_settled && !force_full_validation) {
        // A matching source stamp is safe to trust only after a conservative
        // race window has elapsed since the newest source timestamp; this
        // protects coarse/multigrain filesystems and same-tick edits. A small
        // validation witness records a completed full-digest check once the
        // source has settled, so the next targeted build can take the fast path.
        if (cache_generation_ns > 0 && cache_generation_ns > source_latest_ns &&
            cache_generation_ns - source_latest_ns > kTrackedValidationRaceWindowNs) {
            metadata_settled = true;
        } else {
            const auto witness = read_tracked_validation(root);
            if (witness_matches(witness, stamp, stored_source_digest) &&
                witness.validated_at_ns > source_latest_ns &&
                witness.validated_at_ns - source_latest_ns > kTrackedValidationRaceWindowNs) {
                metadata_settled = true;
            }
        }
    }
    if (!metadata_settled && !has_overlay) {
        const std::uint64_t actual_digest = legacy_v5
            ? source_digest_from_file_legacy(source_path, stamp.size)
            : source_digest_from_file(source_path, stamp.size);
        if (actual_digest == 0 || actual_digest != stored_source_digest) {
            if (stats_enabled) std::fprintf(stderr, "NIFT_TRACKED_STATS validation=full-digest-mismatch\n");
            ::close(fd); return false;
        }
        const std::uint64_t now_ns = current_unix_ns();
        if (now_ns > source_latest_ns && now_ns - source_latest_ns > kTrackedValidationRaceWindowNs)
            write_tracked_validation(root, stored_source_digest, stamp, now_ns);
        if (stats_enabled) std::fprintf(stderr, "NIFT_TRACKED_STATS validation=full-digest\n");
    } else if (stats_enabled) {
        std::fprintf(stderr, "NIFT_TRACKED_STATS validation=metadata-fast-path\n");
    }
    const std::uint64_t records_offset = get64(96);
    const std::uint64_t record_offsets_offset = get64(104);
    const std::uint64_t index_offset = get64(112);
    const std::uint64_t template_offsets_offset = kTrackedCacheV3HeaderSize;
    const std::uint64_t template_offsets_size = (static_cast<std::uint64_t>(template_count) + 1) * sizeof(std::uint32_t);
    if (template_offsets_offset > file_size || template_offsets_size > file_size - template_offsets_offset ||
        records_offset < template_offsets_offset + template_offsets_size ||
        records_offset > record_offsets_offset || record_offsets_offset > file_size) {
        ::close(fd); return false;
    }
    const std::uint64_t template_blob_offset = template_offsets_offset + template_offsets_size;
    const std::uint64_t record_offsets_size = (static_cast<std::uint64_t>(count) + 1) * sizeof(std::uint32_t);
    if (record_offsets_size > file_size - record_offsets_offset) { ::close(fd); return false; }
    const std::uint64_t record_offsets_end = record_offsets_offset + record_offsets_size;
    if (record_offsets_end > std::numeric_limits<std::uint64_t>::max() - 7) { ::close(fd); return false; }
    const std::uint64_t record_checksums_offset = align8_tracked(record_offsets_end);
    const std::uint64_t checksums_size = static_cast<std::uint64_t>(count) * sizeof(std::uint64_t);
    if (record_checksums_offset > file_size || checksums_size > file_size - record_checksums_offset ||
        record_checksums_offset + checksums_size > index_offset || index_offset > file_size) {
        ::close(fd); return false;
    }
    constexpr std::uint32_t kIndexBlockRecords = 64;
    const std::uint64_t index_hashes_size = static_cast<std::uint64_t>(count) * sizeof(std::uint64_t);
    const std::uint64_t index_block_count = (static_cast<std::uint64_t>(count) + kIndexBlockRecords - 1) / kIndexBlockRecords;
    const std::uint64_t index_block_checksums_offset = index_offset + index_hashes_size;
    const std::uint64_t index_block_checksums_size = index_block_count * sizeof(std::uint64_t);
    const std::uint64_t index_indices_offset = index_block_checksums_offset + index_block_checksums_size;
    const std::uint64_t index_size = index_hashes_size + index_block_checksums_size + static_cast<std::uint64_t>(count) * sizeof(std::uint32_t);
    if (index_size > file_size - index_offset || index_offset + index_size != file_size) {
        ::close(fd); return false;
    }
    // Close the cache descriptor on every exit once validation has passed.
    struct CloseFd { int fd; ~CloseFd() { if (fd >= 0) ::close(fd); } } close_fd{fd};
    auto pread_at = [&](std::uint64_t offset, void* out, std::size_t length) -> bool {
        if (offset > file_size || length > file_size - offset) return false;
        auto* target = static_cast<unsigned char*>(out);
        std::size_t got = 0;
        while (got < length) {
            const ssize_t n = ::pread(fd, target + got, length - got, static_cast<off_t>(offset + got));
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) return false;
            got += static_cast<std::size_t>(n);
        }
        return true;
    };
    auto read_u32 = [&](std::uint64_t offset, std::uint32_t& out) -> bool {
        unsigned char raw[4];
        if (!pread_at(offset, raw, sizeof(raw))) return false;
        std::memcpy(&out, raw, sizeof(raw));
        return true;
    };
    auto read_u64 = [&](std::uint64_t offset, std::uint64_t& out) -> bool {
        unsigned char raw[8];
        if (!pread_at(offset, raw, sizeof(raw))) return false;
        std::memcpy(&out, raw, sizeof(raw));
        return true;
    };
    const std::uint64_t template_blob_size = records_offset - template_blob_offset;

    auto read_template = [&](std::uint32_t id, std::string& out) -> bool {
        if (id >= template_count) return false;
        std::uint32_t a = 0, b = 0;
        const std::uint64_t base = template_offsets_offset + static_cast<std::uint64_t>(id) * 4;
        if (!read_u32(base, a) || !read_u32(base + 4, b)) return false;
        if (a > b || b > template_blob_size) return false;
        out.resize(b - a);
        if (!out.empty() && !pread_at(template_blob_offset + a, out.data(), out.size())) return false;
        return true;
    };
    auto read_record = [&](std::uint32_t index, TrackedInfo& out) -> bool {
        if (index >= count) return false;
        std::uint32_t begin = 0, end = 0;
        const std::uint64_t offsets_at = record_offsets_offset + static_cast<std::uint64_t>(index) * 4;
        if (!read_u32(offsets_at, begin) || !read_u32(offsets_at + 4, end)) return false;
        if (begin > end || end > record_offsets_offset - records_offset) return false;
        const std::uint64_t pos = records_offset + begin;
        if (pos > record_offsets_offset || record_offsets_offset - pos < 12) return false;
        std::uint32_t nl = 0, tl = 0, template_id = 0;
        if (!read_u32(pos, nl) || !read_u32(pos + 4, tl) || !read_u32(pos + 8, template_id)) return false;
        if (nl == 0 || nl > (1u << 20) || tl > (1u << 22) || template_id >= template_count) return false;
        if (12 + static_cast<std::uint64_t>(nl) + tl != static_cast<std::uint64_t>(end - begin)) return false;
        if (static_cast<std::uint64_t>(nl) + tl > record_offsets_offset - pos - 12) return false;
        std::string name(nl, '\0'), title(tl, '\0');
        if (!pread_at(pos + 12, name.data(), nl)) return false;
        if (tl && !pread_at(pos + 12 + nl, title.data(), tl)) return false;
        std::string templ;
        if (!read_template(template_id, templ)) return false;
        std::uint64_t stored_checksum = 0;
        if (!read_u64(record_checksums_offset + static_cast<std::uint64_t>(index) * sizeof(std::uint64_t), stored_checksum)) return false;
        if (stored_checksum != tracked_record_checksum(nl, tl, template_id, name.data(), title.data(), templ)) return false;
        if (!valid_tracked_name(name) || !simple_tracked_name(name) ||
            (!templ.empty() && !simple_relative_string(templ))) return false;
        if (!templ.empty()) {
            const std::string mapped = mapped_name(TrackedInfo{name, std::string{}, std::string{}, {}});
            if (fast_content_dir + mapped + config.content_ext == templ ||
                fast_output_dir + mapped + config.output_ext == templ) return false;
        }
        out = TrackedInfo{std::move(name), std::move(title), std::move(templ), {}};
        out.order = index;
        return true;
    };
    const std::uint64_t hashes_offset = index_offset;
    const std::uint64_t indices_offset = index_indices_offset;
    // Large batches are faster to resolve against an in-memory copy of the
    // sorted index than with millions of random pread probes. Small lookups
    // keep the bounded-pread path.
    const bool bulk_index = requested_names.size() >= 65536 && count <= (1u << 24);
    std::vector<std::uint64_t> bulk_hashes;
    std::vector<std::uint32_t> bulk_indices;
    if (bulk_index) {
        bulk_hashes.resize(count);
        bulk_indices.resize(count);
        if (!pread_at(hashes_offset, bulk_hashes.data(),
                      static_cast<std::size_t>(count) * sizeof(std::uint64_t)) ||
            !pread_at(indices_offset, bulk_indices.data(),
                      static_cast<std::size_t>(count) * sizeof(std::uint32_t))) return false;
    }
    auto hash_at = [&](std::size_t i, std::uint64_t& value) -> bool {
        if (bulk_index) { value = bulk_hashes[i]; return true; }
        return read_u64(hashes_offset + static_cast<std::uint64_t>(i) * sizeof(std::uint64_t), value);
    };
    auto index_at = [&](std::size_t i, std::uint32_t& value) -> bool {
        if (bulk_index) { value = bulk_indices[i]; return true; }
        return read_u32(indices_offset + static_cast<std::uint64_t>(i) * sizeof(std::uint32_t), value);
    };
    std::vector<unsigned char> verified_blocks(static_cast<std::size_t>((index_block_count + 7) / 8), 0);
    auto verify_hash_block = [&](std::size_t probe, std::uint32_t* seen, std::size_t& seen_count) -> bool {
        const std::uint32_t block = static_cast<std::uint32_t>(probe / kIndexBlockRecords);
        const unsigned char bit = static_cast<unsigned char>(1u << (block & 7u));
        if (verified_blocks[block >> 3] & bit) return true;
        for (std::size_t i = 0; i < seen_count; ++i) if (seen[i] == block) return true;
        if (seen_count < 64) seen[seen_count++] = block;
        std::uint64_t stored = 0;
        if (!read_u64(index_block_checksums_offset + static_cast<std::uint64_t>(block) * sizeof(std::uint64_t), stored)) return false;
        const std::size_t start = static_cast<std::size_t>(block) * kIndexBlockRecords;
        const std::size_t records = std::min<std::size_t>(kIndexBlockRecords, static_cast<std::size_t>(count) - start);
        std::array<unsigned char, 64 * sizeof(std::uint64_t)> hash_block{};
        std::array<unsigned char, 64 * sizeof(std::uint32_t)> index_block{};
        const char* hash_bytes = nullptr;
        const char* index_bytes = nullptr;
        if (bulk_index) {
            hash_bytes = reinterpret_cast<const char*>(bulk_hashes.data() + start);
            index_bytes = reinterpret_cast<const char*>(bulk_indices.data() + start);
        } else {
            if (!pread_at(hashes_offset + static_cast<std::uint64_t>(start) * sizeof(std::uint64_t),
                          hash_block.data(), records * sizeof(std::uint64_t))) return false;
            if (!pread_at(indices_offset + static_cast<std::uint64_t>(start) * sizeof(std::uint32_t),
                          index_block.data(), records * sizeof(std::uint32_t))) return false;
            hash_bytes = reinterpret_cast<const char*>(hash_block.data());
            index_bytes = reinterpret_cast<const char*>(index_block.data());
        }
        const std::uint64_t actual = tracked_index_block_checksum(hash_bytes, index_bytes, records, legacy_v5);
        if (actual != stored) return false;
        verified_blocks[block >> 3] |= bit;
        return true;
    };
    auto verify_index_absent = [&](std::uint64_t wanted) -> bool {
        std::uint32_t seen[64]; std::size_t seen_count = 0;
        std::size_t lo = 0, hi = count;
        while (lo < hi) {
            const std::size_t mid = lo + (hi - lo) / 2;
            if (!verify_hash_block(mid, seen, seen_count)) return false;
            std::uint64_t value = 0;
            if (!hash_at(mid, value)) return false;
            if (value < wanted) lo = mid + 1;
            else hi = mid;
        }
        return true;
    };
    std::unordered_map<std::string, std::size_t> overlay_add_position;
    if (has_overlay) {
        for (std::size_t i = 0; i < overlay_ptr->add_order.size(); ++i)
            overlay_add_position.emplace(overlay_ptr->add_order[i]->info.name, i);
    }
    std::unordered_map<std::string, std::size_t> seen_index;
    seen_index.reserve(requested_names.size());
    for (std::size_t requested_index = 0; requested_index < requested_names.size(); ++requested_index) {
        const std::string& requested = requested_names[requested_index];
        const auto duplicate = seen_index.find(requested);
        if (duplicate != seen_index.end()) {
            if (found_flags[duplicate->second]) {
                entries[requested_index] = entries[duplicate->second];
                found_flags[requested_index] = 1;
            }
            continue;
        }
        seen_index.emplace(requested, requested_index);
        if (!valid_tracked_name(requested) || !simple_tracked_name(requested)) continue;
        if (has_overlay) {
            auto added = overlay_ptr->added_final.find(std::string_view(requested));
            if (added != overlay_ptr->added_final.end()) {
                TrackedInfo info = added->second->info;
                if (tracking_template_conflicts(root, config, info)) return false;
                auto pos = overlay_add_position.find(requested);
                if (pos != overlay_add_position.end())
                    info.order = count + static_cast<std::uint32_t>(pos->second);
                entries[requested_index] = std::move(info);
                found_flags[requested_index] = 1;
                continue;
            }
            if (overlay_ptr->base_suppressed.count(std::string_view(requested))) continue;
        }
        const std::uint64_t wanted = tracked_name_hash(requested);
        std::size_t lo = 0, hi = count;
        while (lo < hi) {
            const std::size_t mid = lo + (hi - lo) / 2;
            std::uint64_t value = 0;
            if (!hash_at(mid, value)) return false;
            if (value < wanted) lo = mid + 1;
            else hi = mid;
        }
        bool found_name = false;
        std::uint32_t verify_seen[64]; std::size_t verify_seen_count = 0;
        for (std::size_t pos = lo; pos < count; ++pos) {
            std::uint64_t value = 0;
            if (!hash_at(pos, value)) return false;
            if (value != wanted) break;
            if (!verify_hash_block(pos, verify_seen, verify_seen_count)) return false;
            std::uint32_t record_index = 0;
            if (!index_at(pos, record_index)) return false;
            TrackedInfo info;
            if (!read_record(record_index, info)) return false;
            if (info.name == requested) {
                entries[requested_index] = std::move(info);
                found_flags[requested_index] = 1;
                found_name = true;
                break;
            }
        }
        if (!found_name && !verify_index_absent(wanted)) return false;
    }
    // The selected records are only authoritative for the source snapshot the
    // cache validation was bound to. A concurrent source modification during
    // validation rejects the indexed path so the caller falls back to a full
    // load instead of building from mixed tracking state.
    if (has_overlay) {
        if (!same_source_stamp(current_stamp, source_stamp_of(source_path))) {
            entries.clear();
            found_flags.clear();
            return false;
        }
    } else if (!same_source_stamp(stamp, source_stamp_of(source_path))) {
        entries.clear();
        found_flags.clear();
        return false;
    }
    total_count = has_overlay ? overlay_ptr->header.final_count : count;
    return true;
}

bool load_tracked_targets_batch(const fs::path& root, const Config& config,
                                const std::vector<std::string>& requested_names,
                                std::vector<TrackedInfo>& entries,
                                std::vector<unsigned char>& found_flags,
                                std::size_t& total_count, std::string& error) {
    return load_tracked_targets_batch_impl(root, config, requested_names, entries, found_flags,
                                           total_count, error, nullptr);
}

bool load_tracked_targets(const fs::path& root, const Config& config,
                          const std::vector<std::string>& requested_names,
                          std::vector<TrackedInfo>& entries,
                          std::size_t& total_count, std::string& error) {
    std::vector<TrackedInfo> aligned;
    std::vector<unsigned char> present;
    std::string batch_error;
    if (!load_tracked_targets_batch(root, config, requested_names, aligned, present, total_count, batch_error))
        return false;
    entries.clear();
    std::unordered_set<std::string> seen;
    for (std::size_t i = 0; i < requested_names.size() && i < aligned.size(); ++i) {
        if (!present[i]) continue;
        if (!seen.insert(requested_names[i]).second) continue;
        entries.emplace_back(std::move(aligned[i]));
    }
    error = std::move(batch_error);
    return true;
}
#else
bool load_tracked_targets_batch(const fs::path&, const Config&, const std::vector<std::string>&,
                                std::vector<TrackedInfo>& entries,
                                std::vector<unsigned char>& found_flags,
                                std::size_t& total_count, std::string&) {
    entries.clear();
    found_flags.clear();
    total_count = 0;
    return false;
}
bool load_tracked_targets(const fs::path&, const Config&, const std::vector<std::string>&,
                          std::vector<TrackedInfo>& entries, std::size_t& total_count, std::string&) {
    entries.clear();
    total_count = 0;
    return false;
}
#endif

bool discover_target_hooks(const fs::path& root, const Config& config,
                           std::vector<TrackedInfo>& tracked, std::string& error) {
    for (auto& info : tracked) {
        const std::string relative = relative_of(root, content_path_of(root, config, info).lexically_normal());
        const std::size_t slash = relative.find_last_of('/');
        const std::string parent = slash == std::string::npos ? std::string{} : relative.substr(0, slash);
        const std::size_t start = slash == std::string::npos ? 0 : slash + 1;
        const std::string filename = relative.substr(start);
        const std::string extension = info.content_ext_value().empty() ? config.content_ext : info.content_ext_value();
        if (filename.size() <= extension.size() ||
            filename.compare(filename.size() - extension.size(), extension.size(), extension) != 0) continue;
        const std::string stem = filename.substr(0, filename.size() - extension.size());
        const std::string prefix = parent.empty() ? std::string{} : parent + "/";
        auto present = [&](const std::string& name) {
            return filesystem::path_exists(root / fs::path(prefix + name));
        };
        for (const auto& phase : {"pre-build", "build", "post-build"}) {
            const std::string canonical = stem + "." + phase + ".f";
            const std::string legacy = stem + "-" + phase + ".f";
            const bool canonical_present = present(canonical);
            const bool legacy_present = std::string(phase) != "build" && present(legacy);
            if (canonical_present && legacy_present) {
                error = "tracked '" + info.name + "': both dotted and deprecated sidecars exist; remove or explicitly select one";
                return false;
            }
            if (canonical_present) info.mutable_pipeline().discovered_hooks[phase] = prefix + canonical;
            else if (legacy_present) info.mutable_pipeline().discovered_hooks[phase] = prefix + legacy;
        }
    }
    return true;
}

} // namespace project_read

#ifndef _WIN32
namespace project_read {
bool validate_tracked_cache_source(const fs::path& root, const Config& config,
                                   TrackedCacheSource& out) {
    out = TrackedCacheSource{};
    std::string fast_content_dir, fast_output_dir;
    if (!simple_dir_string(config.content_dir, fast_content_dir) ||
        !simple_dir_string(config.output_dir, fast_output_dir)) return false;
    if (!recover_tracking_transaction(root)) return false;
    TrackingLock tracking_read_lock;
    if (!tracking_mutation_lock_held && !tracking_read_lock.acquire(root, false, true)) return false;
    if (filesystem::path_exists(root / ".nift/public/tracked-overlay.bin")) return false;
    const fs::path source_path = root / ".nift/tracked.json";
    const SourceStamp stamp = source_stamp_of(source_path);
    if (!stamp.valid) return false;
    const fs::path cache_path = root / ".nift/public/tracked-cache.bin";
    int fd;
    do fd = ::open(cache_path.c_str(), O_RDONLY | O_CLOEXEC);
    while (fd < 0 && errno == EINTR);
    if (fd < 0) return false;
    struct stat st{};
    if (::fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) ||
        st.st_size < static_cast<off_t>(kTrackedCacheV3HeaderSize)) { ::close(fd); return false; }
    std::array<unsigned char, kTrackedCacheV3HeaderSize> header{};
    std::size_t header_read = 0;
    while (header_read < header.size()) {
        const ssize_t n = ::pread(fd, header.data() + header_read, header.size() - header_read, static_cast<off_t>(header_read));
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) { ::close(fd); return false; }
        header_read += static_cast<std::size_t>(n);
    }
    struct CloseFd { int fd; ~CloseFd() { if (fd >= 0) ::close(fd); } } close_fd{fd};
    if (std::memcmp(header.data(), kTrackedCacheMagic, 16) != 0) return false;
    auto get32 = [&](std::size_t at) { std::uint32_t v = 0; std::memcpy(&v, header.data() + at, 4); return v; };
    auto get64 = [&](std::size_t at) { std::uint64_t v = 0; std::memcpy(&v, header.data() + at, 8); return v; };
    auto geti64 = [&](std::size_t at) { std::int64_t v = 0; std::memcpy(&v, header.data() + at, 8); return v; };
    const std::uint32_t cache_version = get32(16);
    if (cache_version != kTrackedCacheVersionV5 && cache_version != kTrackedCacheVersionV6) return false;
    const bool legacy_v5 = cache_version == kTrackedCacheVersionV5;
    const std::uint64_t stored_source_hash = get64(24);
    const std::uint64_t stored_config_hash = get64(32);
    const std::uint64_t stored_size = get64(40);
    const std::uint32_t count = get32(48);
    const std::uint32_t template_count = get32(52);
    const std::uint64_t stored_source_digest = get64(120);
    const std::uint64_t cache_generation_ns =
        (static_cast<std::uint64_t>(get32(92)) << 32) | static_cast<std::uint64_t>(get32(76));
    if (cache_generation_ns > current_unix_ns() + 86400000000000ull) return false;
    if (stored_config_hash != tracked_config_hash(config) ||
        stored_size != stamp.size || count < large_project_threshold() || count > (1u << 27) ||
        template_count > (1u << 20) ||
        geti64(64) != stamp.mtime_seconds || get32(72) != stamp.mtime_nanoseconds ||
        geti64(80) != stamp.ctime_seconds || get32(88) != stamp.ctime_nanoseconds ||
        (stamp.mtime_nanoseconds == 0 && stamp.ctime_nanoseconds == 0)) return false;
    if (stored_source_digest == 0) return false;
    const bool force_full_validation = tracked_full_validation_forced();
    const bool stats_enabled = [] {
        const char* value = std::getenv("NIFT_TRACKED_STATS");
        return value && *value && std::string(value) != "0";
    }();
    const std::uint64_t source_latest_ns = stamp_latest_ns(stamp);
    bool metadata_settled = false;
    if (!force_full_validation) {
        if (cache_generation_ns > 0 && cache_generation_ns > source_latest_ns &&
            cache_generation_ns - source_latest_ns > kTrackedValidationRaceWindowNs) {
            metadata_settled = true;
        } else {
            const auto witness = read_tracked_validation(root);
            if (witness_matches(witness, stamp, stored_source_digest) &&
                witness.validated_at_ns > source_latest_ns &&
                witness.validated_at_ns - source_latest_ns > kTrackedValidationRaceWindowNs) {
                metadata_settled = true;
            }
        }
    }
    if (!metadata_settled) {
        const std::uint64_t actual_digest = legacy_v5
            ? source_digest_from_file_legacy(source_path, stamp.size)
            : source_digest_from_file(source_path, stamp.size);
        if (actual_digest == 0 || actual_digest != stored_source_digest) {
            if (stats_enabled) std::fprintf(stderr, "NIFT_TRACKED_STATS validation=full-digest-mismatch\n");
            return false;
        }
        const std::uint64_t now_ns = current_unix_ns();
        if (now_ns > source_latest_ns && now_ns - source_latest_ns > kTrackedValidationRaceWindowNs)
            write_tracked_validation(root, stored_source_digest, stamp, now_ns);
        if (stats_enabled) std::fprintf(stderr, "NIFT_TRACKED_STATS validation=full-digest\n");
    } else if (stats_enabled) {
        std::fprintf(stderr, "NIFT_TRACKED_STATS validation=metadata-fast-path\n");
    }
    if (!same_source_stamp(stamp, source_stamp_of(source_path))) return false;
    out.source_hash = stored_source_hash;
    out.config_hash = stored_config_hash;
    out.source_size = stored_size;
    out.source_digest = stored_source_digest;
    out.mtime_seconds = stamp.mtime_seconds;
    out.mtime_nanoseconds = stamp.mtime_nanoseconds;
    out.ctime_seconds = stamp.ctime_seconds;
    out.ctime_nanoseconds = stamp.ctime_nanoseconds;
    out.tracked_count = count;
    return true;
}
}
#else
namespace project_read {
bool validate_tracked_cache_source(const fs::path&, const Config&, TrackedCacheSource& out) {
    out = TrackedCacheSource{};
    return false;
}
}
#endif
