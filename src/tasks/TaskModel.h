#pragma once
#include "TaskDefinition.h"
#include "Json.h"

#include <cmath>
#include <limits>
#include <set>
#include <string>

namespace nift::tasks {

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
    for (const auto& item : raw) {
        std::string normalized;
        if (!normalize_relative_pattern(item, normalized)) {
            error = context + " '" + key + "' entry '" + item +
                    "' must be a relative path within the project (no '..' or absolute paths)";
            return false;
        }
        if (outputs && is_private_task_path(normalized)) {
            error = context + " output '" + item + "' cannot refer to Nift or Git metadata";
            return false;
        }
        if (std::find(out.begin(), out.end(), normalized) == out.end())
            out.push_back(std::move(normalized));
    }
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
        "command", "script", "dependsOn", "inputs", "outputs", "cwd", "args",
        "env", "envInputs", "cache", "portable", "description", "resources",
        "toolchain"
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
            } else {
                error = context + " has unknown resource key '" + entry.first + "'";
                return false;
            }
        }
        task.resources.cpu = static_cast<int>(cpu);
        task.resources.memory_mb = memory;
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
