#pragma once
#include "TaskDefinition.h"
#include "Json.h"

#include <cmath>
#include <limits>
#include <set>
#include <string>

namespace nift::tasks {

inline bool parse_task_table(const json::Document& table,
                             std::map<std::string, TaskDefinition>& tasks,
                             std::string& error);

namespace detail {

inline bool contains_nul(const std::string& value) {
    return value.find('\0') != std::string::npos;
}

inline bool has_command_word(const std::string& command) {
    for (std::size_t i = 0; i < command.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(command[i]);
        if (std::isspace(c)) continue;
        if (c == '\\' && i + 1 < command.size() && command[i + 1] == '\n') {
            ++i;
            continue;
        }
        return true;
    }
    return false;
}

inline bool read_string(const json::Document& d, const std::string& context,
                        const std::string& key, std::string& out, std::string& error) {
    if (!d.has(key)) return true;
    const auto& value = d[key];
    if (!value.is_string()) {
        error = context + " '" + key + "' must be a string";
        return false;
    }
    if (contains_nul(value.string)) {
        error = context + " '" + key + "' cannot contain a NUL byte";
        return false;
    }
    out = value.string;
    return true;
}

inline bool read_string_array(const json::Document& d, const std::string& context,
                              const std::string& key, std::vector<std::string>& out,
                              std::string& error, bool allow_empty = false) {
    if (!d.has(key)) return true;
    const auto& value = d[key];
    if (!value.is_array()) {
        error = context + " '" + key + "' must be an array of strings";
        return false;
    }
    out.clear();
    for (const auto& item : value.array) {
        if (!item.is_string() || (!allow_empty && item.string.empty()) ||
            contains_nul(item.string)) {
            error = context + " '" + key + "' must contain non-empty strings without NUL bytes";
            return false;
        }
        out.push_back(item.string);
    }
    return true;
}

inline bool read_bool(const json::Document& d, const std::string& context,
                      const std::string& key, bool& out, std::string& error) {
    if (!d.has(key)) return true;
    const auto& value = d[key];
    if (!value.is_bool()) {
        error = context + " '" + key + "' must be true or false";
        return false;
    }
    out = value.boolean;
    return true;
}

inline bool read_integer(const json::Document& value, long long minimum, long long maximum,
                         long long& out) {
    if (!value.is_number() || !std::isfinite(value.num)) return false;
    if (std::floor(value.num) != value.num) return false;
    if (value.num < static_cast<double>(minimum) || value.num > static_cast<double>(maximum))
        return false;
    out = static_cast<long long>(value.num);
    return true;
}

inline bool parse_pattern_list(const json::Document& d, const std::string& context,
                               const std::string& key, std::vector<std::string>& out,
                               std::string& error, bool outputs) {
    std::vector<std::string> raw;
    if (!read_string_array(d, context, key, raw, error)) return false;
    out.clear();
    auto append_pattern = [&](const std::string& item, bool allow_reference, bool allow_exclusion) -> bool {
        if (item.empty() || contains_nul(item)) {
            error = context + " '" + key + "' entries must be non-empty strings";
            return false;
        }
        if (allow_reference && item.size() > 1 && item.front() == '@') {
            const std::string name = item.substr(1);
            if (!valid_task_name(name) || name.find('/') != std::string::npos) {
                error = context + " '" + key + "' has an invalid set reference '" + item + "'";
                return false;
            }
            if (std::find(out.begin(), out.end(), item) == out.end()) out.push_back(item);
            return true;
        }
        bool excluded = false;
        std::string body = item;
        if (item.front() == '!') {
            if (!allow_exclusion) {
                error = context + " '" + key + "' entry '" + item + "' cannot use exclusive '!' prefix here";
                return false;
            }
            excluded = true;
            body = item.substr(1);
            if (body.empty()) {
                error = context + " '" + key + "' has an empty exclusion pattern";
                return false;
            }
        }
        std::string normalized;
        if (!normalize_relative_pattern(body, normalized)) {
            error = context + " '" + key + "' entry '" + item +
                    "' must be a relative path within the project (no '..' or absolute paths)";
            return false;
        }
        if (outputs && is_private_task_path(normalized)) {
            error = context + " output '" + item + "' cannot refer to Nift or Git metadata";
            return false;
        }
        const std::string stored = (excluded ? "!" : "") + normalized;
        if (std::find(out.begin(), out.end(), stored) == out.end())
            out.push_back(stored);
        return true;
    };
    for (const auto& item : raw)
        if (!append_pattern(item, true, true)) return false;
    return true;
}

inline bool parse_task_definition(const std::string& name, const json::Document& value,
                                  TaskDefinition& task, std::string& error) {
    task = TaskDefinition{};
    task.name = name;
    const std::string context = "task '" + name + "'";
    if (!value.is_object()) {
        error = "tasks must be an object mapping names to command strings or task objects";
        return false;
    }
    static const std::set<std::string> allowed = {
        "command", "script", "dependsOn", "dependsOnContent", "inputs", "outputs",
        "cwd", "args", "env", "envInputs", "cache", "portable", "description",
        "resources", "toolchain", "toolchains", "externalInputs", "exclusiveResources",
        "exclusive"
    };
    for (const auto& entry : value.object) {
        if (!allowed.count(entry.first)) {
            error = context + " has unknown key '" + entry.first + "'";
            return false;
        }
    }
    if (!read_string(value, context, "command", task.command, error)) return false;
    if (!read_string(value, context, "script", task.script, error)) return false;
    if (!read_string(value, context, "cwd", task.cwd, error)) return false;
    if (!read_string(value, context, "description", task.description, error)) return false;
    if (task.command.empty() == task.script.empty()) {
        error = context + " must declare exactly one of 'command' or 'script'";
        return false;
    }
    if (!task.command.empty()) {
        if (!has_command_word(task.command)) {
            error = context + " must contain a command";
            return false;
        }
    } else {
        std::string normalized;
        if (!normalize_relative_pattern(task.script, normalized)) {
            error = context + " script must be a relative path within the project";
            return false;
        }
        task.script = normalized;
    }
    if (!task.cwd.empty()) {
        std::string normalized;
        if (!normalize_relative_pattern(task.cwd, normalized)) {
            error = context + " working directory must be relative and within the project";
            return false;
        }
        task.cwd = normalized;
    }
    if (!read_string_array(value, context, "dependsOn", task.depends_on, error)) return false;
    for (const auto& dependency : task.depends_on) {
        if (!valid_task_name(dependency) || dependency.find('\n') != std::string::npos) {
            error = context + " has an invalid dependency name";
            return false;
        }
    }
    if (!read_string_array(value, context, "dependsOnContent", task.depends_on_content, error)) return false;
    for (const auto& dependency : task.depends_on_content) {
        if (!valid_task_name(dependency) || dependency.find('\n') != std::string::npos) {
            error = context + " has an invalid content dependency name";
            return false;
        }
    }
    if (!parse_pattern_list(value, context, "inputs", task.inputs, error, false)) return false;
    if (!parse_pattern_list(value, context, "outputs", task.outputs, error, true)) return false;
    if (!read_string_array(value, context, "args", task.args, error, true)) return false;
    if (!read_string_array(value, context, "envInputs", task.env_inputs, error)) return false;
    for (const auto& name : task.env_inputs) {
        if (name.find('=') != std::string::npos) {
            error = context + " has an invalid envInputs name";
            return false;
        }
    }
    if (!read_string_array(value, context, "toolchain", task.toolchain, error)) return false;
    for (const auto& probe : task.toolchain) {
        if (!has_command_word(probe)) {
            error = context + " toolchain probe must contain a command";
            return false;
        }
    }
    if (!read_string_array(value, context, "toolchains", task.toolchain_refs, error)) return false;
    for (const auto& ref : task.toolchain_refs) {
        if (!valid_task_name(ref) || ref.find('/') != std::string::npos) {
            error = context + " has an invalid named toolchain reference '" + ref + "'";
            return false;
        }
    }
    if (!read_string_array(value, context, "externalInputs", task.external_inputs, error)) return false;
    for (const auto& ref : task.external_inputs) {
        if (!valid_task_name(ref) || ref.find('/') != std::string::npos) {
            error = context + " has an invalid external input reference '" + ref + "'";
            return false;
        }
    }
    if (value.has("exclusiveResources") || value.has("exclusive")) {
        if (value.has("exclusiveResources") && value.has("exclusive")) {
            error = context + " cannot declare both 'exclusive' and 'exclusiveResources'";
            return false;
        }
        const auto& key = value.has("exclusiveResources") ? "exclusiveResources" : "exclusive";
        if (!read_string_array(value, context, key, task.exclusive_resources, error)) return false;
        for (const auto& name : task.exclusive_resources) {
            if (!valid_resource_name(name)) {
                error = context + " has an invalid exclusive resource name '" + name + "'";
                return false;
            }
        }
    }
    if (!read_bool(value, context, "cache", task.cache, error)) return false;
    if (!read_bool(value, context, "portable", task.portable, error)) return false;

    if (value.has("env")) {
        const auto& env = value["env"];
        if (!env.is_object()) {
            error = context + " 'env' must be an object mapping names to string values";
            return false;
        }
        for (const auto& entry : env.object) {
            if (entry.first.empty() || entry.first.find('=') != std::string::npos ||
                contains_nul(entry.first)) {
                error = context + " has an invalid environment variable name";
                return false;
            }
            if (!entry.second.is_string() || contains_nul(entry.second.string)) {
                error = context + " environment value for '" + entry.first + "' must be a string";
                return false;
            }
            task.env[entry.first] = entry.second.string;
        }
    }
    if (value.has("resources")) {
        const auto& resources = value["resources"];
        if (!resources.is_object()) {
            error = context + " 'resources' must be an object";
            return false;
        }
        long long cpu = task.resources.cpu;
        long long memory = task.resources.memory_mb;
        for (const auto& entry : resources.object) {
            long long parsed = 0;
            if (entry.first == "cpu" || entry.first == "cpuSlots") {
                if (!read_integer(entry.second, 1, 1024, parsed)) {
                    error = context + " resource 'cpu' must be an integer between 1 and 1024";
                    return false;
                }
                cpu = parsed;
            } else if (entry.first == "memoryMb" || entry.first == "memoryMB") {
                if (!read_integer(entry.second, 0, 1LL << 40, parsed)) {
                    error = context + " resource 'memoryMb' must be a non-negative integer";
                    return false;
                }
                memory = parsed;
            } else if (valid_resource_name(entry.first)) {
                if (!read_integer(entry.second, 0, 1LL << 40, parsed)) {
                    error = context + " resource '" + entry.first +
                            "' must be a non-negative integer";
                    return false;
                }
                task.resources.named[entry.first] = parsed;
            } else {
                error = context + " has invalid resource name '" + entry.first + "'";
                return false;
            }
        }
        task.resources.cpu = static_cast<int>(cpu);
        task.resources.memory_mb = memory;
    }
    return true;
}

inline bool parse_string_table(const json::Document* table, const std::string& label,
                               std::map<std::string, std::vector<std::string>>& sets,
                               std::string& error) {
    sets.clear();
    if (table == nullptr) return true;
    if (!table->is_object()) {
        error = label + " must be an object mapping names to pattern arrays";
        return false;
    }
    for (const auto& entry : table->object) {
        if (!valid_task_name(entry.first) || entry.first.find('/') != std::string::npos) {
            error = label + " has an invalid name '" + entry.first + "'";
            return false;
        }
        if (!entry.second.is_array()) {
            error = label + " '" + entry.first + "' must be an array of strings";
            return false;
        }
        std::vector<std::string> patterns;
        for (const auto& item : entry.second.array) {
            if (!item.is_string() || item.string.empty() || contains_nul(item.string)) {
                error = label + " '" + entry.first + "' must contain non-empty strings";
                return false;
            }
            patterns.push_back(item.string);
        }
        sets[entry.first] = std::move(patterns);
    }
    return true;
}

inline bool expand_pattern_sets(std::map<std::string, std::vector<std::string>>& sets,
                                const std::string& label, std::string& error) {
    auto expand_one = [&](const std::string& name, std::vector<std::string>& out,
                          std::set<std::string>& stack, auto& self) -> bool {
        if (!stack.insert(name).second) {
            error = label + " contains a cyclic reference involving '" + name + "'";
            return false;
        }
        auto found = sets.find(name);
        if (found == sets.end()) {
            error = label + " references unknown set '" + name + "'";
            return false;
        }
        std::vector<std::string> result;
        for (const auto& item : found->second) {
            if (item.size() > 1 && item.front() == '@') {
                const std::string ref = item.substr(1);
                std::vector<std::string> nested;
                if (!self(ref, nested, stack, self)) return false;
                for (const auto& nested_item : nested)
                    if (std::find(result.begin(), result.end(), nested_item) == result.end())
                        result.push_back(nested_item);
            } else if (std::find(result.begin(), result.end(), item) == result.end()) {
                result.push_back(item);
            }
        }
        stack.erase(name);
        out = std::move(result);
        return true;
    };
    std::map<std::string, std::vector<std::string>> expanded;
    for (const auto& entry : sets) {
        std::vector<std::string> values;
        std::set<std::string> stack;
        if (!expand_one(entry.first, values, stack, expand_one)) return false;
        expanded[entry.first] = std::move(values);
    }
    sets = std::move(expanded);
    return true;
}

inline bool resolve_task_pattern_sets(std::map<std::string, TaskDefinition>& tasks,
                                      const std::map<std::string, std::vector<std::string>>& input_sets,
                                      const std::map<std::string, std::vector<std::string>>& output_sets,
                                      std::string& error) {
    auto resolve = [&](std::vector<std::string>& patterns, const std::string& context,
                       const std::string& key, bool outputs) -> bool {
        std::vector<std::string> result;
        for (const auto& item : patterns) {
            if (item.size() > 1 && item.front() == '@') {
                const auto& sets = outputs ? output_sets : input_sets;
                const auto found = sets.find(item.substr(1));
                if (found == sets.end()) {
                    error = "task '" + context + "' '" + key + "' references unknown " +
                            (outputs ? "output set" : "input set") + " '" + item.substr(1) + "'";
                    return false;
                }
                for (const auto& pattern : found->second) {
                    if (std::find(result.begin(), result.end(), pattern) == result.end())
                        result.push_back(pattern);
                }
            } else if (std::find(result.begin(), result.end(), item) == result.end()) {
                result.push_back(item);
            }
        }
        patterns = std::move(result);
        return true;
    };
    auto validate = [&](std::vector<std::string>& patterns, const std::string& context,
                        const std::string& key, bool outputs) -> bool {
        std::vector<std::string> normalized_patterns;
        for (const auto& item : patterns) {
            const bool excluded = !item.empty() && item.front() == '!';
            const std::string body = excluded ? item.substr(1) : item;
            if (body.empty()) {
                error = "task '" + context + "' '" + key + "' has an empty exclusion pattern";
                return false;
            }
            std::string normalized;
            if (!normalize_relative_pattern(body, normalized)) {
                error = "task '" + context + "' '" + key + "' entry '" + item +
                        "' must be a relative path within the project";
                return false;
            }
            if (outputs && is_private_task_path(normalized)) {
                error = "task '" + context + "' output '" + item +
                        "' cannot refer to Nift or Git metadata";
                return false;
            }
            const std::string stored = (excluded ? "!" : "") + normalized;
            if (std::find(normalized_patterns.begin(), normalized_patterns.end(), stored) ==
                normalized_patterns.end())
                normalized_patterns.push_back(stored);
        }
        patterns = std::move(normalized_patterns);
        return true;
    };
    for (auto& entry : tasks) {
        if (!resolve(entry.second.inputs, entry.first, "inputs", false) ||
            !resolve(entry.second.outputs, entry.first, "outputs", true) ||
            !validate(entry.second.inputs, entry.first, "inputs", false) ||
            !validate(entry.second.outputs, entry.first, "outputs", true))
            return false;
    }
    return true;
}

inline bool parse_toolchains(const json::Document* table,
                             std::map<std::string, ToolchainDefinition>& out,
                             std::string& error) {
    out.clear();
    if (table == nullptr) return true;
    if (!table->is_object()) {
        error = "toolchains must be an object mapping names to toolchain objects";
        return false;
    }
    static const std::set<std::string> allowed = {
        "command", "cwd", "inputs", "envInputs", "externalInputs", "persistent"
    };
    for (const auto& entry : table->object) {
        if (!valid_task_name(entry.first) || entry.first.find('/') != std::string::npos) {
            error = "toolchains has an invalid name '" + entry.first + "'";
            return false;
        }
        const auto& value = entry.second;
        const std::string context = "toolchain '" + entry.first + "'";
        if (!value.is_object()) {
            error = context + " must be an object";
            return false;
        }
        for (const auto& item : value.object) {
            if (!allowed.count(item.first)) {
                error = context + " has unknown key '" + item.first + "'";
                return false;
            }
        }
        ToolchainDefinition def;
        def.name = entry.first;
        if (!read_string(value, context, "command", def.command, error)) return false;
        if (def.command.empty() || !has_command_word(def.command)) {
            error = context + " must declare a command";
            return false;
        }
        if (!read_string(value, context, "cwd", def.cwd, error)) return false;
        if (!def.cwd.empty()) {
            std::string normalized;
            if (!normalize_relative_pattern(def.cwd, normalized)) {
                error = context + " cwd must be a relative path within the project";
                return false;
            }
            def.cwd = normalized;
        }
        if (!read_string_array(value, context, "inputs", def.inputs, error)) return false;
        for (auto& pattern : def.inputs) {
            std::string normalized;
            const bool excluded = pattern_is_exclusion(pattern);
            if (!normalize_relative_pattern(pattern_body(pattern), normalized)) {
                error = context + " input '" + pattern + "' must be a relative path within the project";
                return false;
            }
            pattern = (excluded ? "!" : "") + normalized;
        }
        if (!read_string_array(value, context, "envInputs", def.env_inputs, error)) return false;
        for (const auto& name : def.env_inputs) {
            if (name.find('=') != std::string::npos) {
                error = context + " has an invalid envInputs name";
                return false;
            }
        }
        if (!read_string_array(value, context, "externalInputs", def.external_inputs, error))
            return false;
        for (const auto& ref : def.external_inputs) {
            if (!valid_task_name(ref) || ref.find('/') != std::string::npos) {
                error = context + " has an invalid external input reference '" + ref + "'";
                return false;
            }
        }
        if (!read_bool(value, context, "persistent", def.persistent, error)) return false;
        out[def.name] = std::move(def);
    }
    return true;
}

inline bool parse_external_inputs(const json::Document* table,
                                  std::map<std::string, ExternalInputDefinition>& out,
                                  std::string& error) {
    out.clear();
    if (table == nullptr) return true;
    if (!table->is_object()) {
        error = "externalInputs must be an object mapping names to external input objects";
        return false;
    }
    static const std::set<std::string> allowed = {
        "path", "inputs", "envInputs", "portable", "allowMissing"
    };
    for (const auto& entry : table->object) {
        if (!valid_task_name(entry.first) || entry.first.find('/') != std::string::npos) {
            error = "externalInputs has an invalid name '" + entry.first + "'";
            return false;
        }
        const auto& value = entry.second;
        const std::string context = "externalInput '" + entry.first + "'";
        if (!value.is_object()) {
            error = context + " must be an object";
            return false;
        }
        for (const auto& item : value.object) {
            if (!allowed.count(item.first)) {
                error = context + " has unknown key '" + item.first + "'";
                return false;
            }
        }
        ExternalInputDefinition def;
        def.name = entry.first;
        if (!value.has("path")) {
            error = context + " must declare 'path'";
            return false;
        }
        if (!read_string(value, context, "path", def.path, error)) return false;
        if (def.path.empty() || contains_nul(def.path)) {
            error = context + " path must be a non-empty string";
            return false;
        }
        if (!read_string_array(value, context, "inputs", def.inputs, error)) return false;
        for (auto& pattern : def.inputs) {
            std::string normalized;
            const bool excluded = pattern_is_exclusion(pattern);
            if (!normalize_relative_pattern(pattern_body(pattern), normalized)) {
                error = context + " input '" + pattern + "' must be a relative path";
                return false;
            }
            pattern = (excluded ? "!" : "") + normalized;
        }
        if (!read_string_array(value, context, "envInputs", def.env_inputs, error)) return false;
        for (const auto& name : def.env_inputs) {
            if (name.find('=') != std::string::npos) {
                error = context + " has an invalid envInputs name";
                return false;
            }
        }
        if (!read_bool(value, context, "portable", def.portable, error)) return false;
        if (!read_bool(value, context, "allowMissing", def.allow_missing, error)) return false;
        out[def.name] = std::move(def);
    }
    return true;
}

inline bool parse_resource_capacities(const json::Document* table,
                                      std::map<std::string, long long>& out,
                                      std::string& error) {
    out.clear();
    if (table == nullptr) return true;
    if (!table->is_object()) {
        error = "resources must be an object mapping names to capacities";
        return false;
    }
    for (const auto& entry : table->object) {
        if (!valid_resource_name(entry.first)) {
            error = "resources has an invalid name '" + entry.first + "'";
            return false;
        }
        long long value = 0;
        if (!read_integer(entry.second, 0, 1LL << 40, value)) {
            error = "resource '" + entry.first + "' must be a non-negative integer";
            return false;
        }
        out[entry.first] = value;
    }
    return true;
}

inline bool parse_workspace_config(const json::Document* value, WorkspaceConfig& workspace,
                                   std::string& error) {
    workspace = WorkspaceConfig{};
    if (value == nullptr) return true;
    if (!value->is_object()) {
        error = "workspace must be an object";
        return false;
    }
    static const std::set<std::string> allowed = {
        "projects", "tasks", "adapter", "packageScripts", "projectFile", "resources"
    };
    for (const auto& item : value->object) {
        if (!allowed.count(item.first)) {
            error = "workspace has unknown key '" + item.first + "'";
            return false;
        }
    }
    workspace.enabled = true;
    if (!read_string_array(*value, "workspace", "projects", workspace.project_patterns, error))
        return false;

    for (const auto& pattern : workspace.project_patterns) {
        std::string normalized;
        if (!normalize_relative_pattern(pattern, normalized)) {
            error = "workspace project pattern '" + pattern + "' must be a relative path";
            return false;
        }
    }
    if (value->has("tasks")) {
        if (!parse_task_table((*value)["tasks"], workspace.tasks, error)) return false;
        for (const auto& entry : workspace.tasks) {
            if (entry.second.has_command() == entry.second.is_script()) {
                error = "workspace task '" + entry.first + "' must declare command or script";
                return false;
            }
        }
    }
    if (!read_string(*value, "workspace", "adapter", workspace.adapter, error)) return false;
    if (!workspace.adapter.empty() && workspace.adapter != "js") {
        error = "workspace adapter '" + workspace.adapter + "' is not supported (expected 'js')";
        return false;
    }
    if (workspace.project_patterns.empty() && workspace.adapter.empty()) {
        error = "workspace must declare at least one project path or pattern";
        return false;
    }
    if (!read_bool(*value, "workspace", "packageScripts", workspace.package_scripts, error))
        return false;
    if (!read_string(*value, "workspace", "projectFile", workspace.project_file, error))
        return false;
    if (!workspace.project_file.empty()) {
        std::string normalized;
        if (!normalize_relative_pattern(workspace.project_file, normalized)) {
            error = "workspace projectFile must be a relative path";
            return false;
        }
        workspace.project_file = normalized;
    }
    if (value->has("resources")) {
        // Workspace resource capacities are parsed into the shared capacity map
        // by ProjectRead; validate shape here.
        std::map<std::string, long long> ignored;
        if (!parse_resource_capacities(&(*value)["resources"], ignored, error)) return false;
    }
    return true;
}

} // namespace detail

inline bool parse_task_table(const json::Document& table,
                             std::map<std::string, TaskDefinition>& tasks,
                             std::string& error) {
    tasks.clear();
    if (!table.is_object()) {
        error = "tasks must be an object mapping names to command strings";
        return false;
    }
    for (const auto& entry : table.object) {
        const std::string& name = entry.first;
        const auto& value = entry.second;
        if (!valid_task_name(name)) {
            error = "task names must be non-empty and cannot contain control characters";
            return false;
        }
        TaskDefinition task;
        if (value.is_string()) {
            if (value.string.empty()) {
                error = "task '" + name + "' must have a non-empty command string";
                return false;
            }
            if (detail::contains_nul(value.string)) {
                error = "task '" + name + "' command cannot contain a NUL byte";
                return false;
            }
            if (!detail::has_command_word(value.string)) {
                error = "task '" + name + "' must contain a command";
                return false;
            }
            task.name = name;
            task.command = value.string;
        } else if (!detail::parse_task_definition(name, value, task, error)) {
            return false;
        }
        tasks[name] = std::move(task);
    }
    return true;
}

} // namespace nift::tasks
