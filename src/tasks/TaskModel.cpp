#include "TaskModel.h"
#include "Types.h"

#include <cctype>
#include <unordered_set>

namespace nift::tasks {

namespace detail {

bool contains_nul(const std::string& value) {
    return value.find('\0') != std::string::npos;
}

bool has_command_word(const std::string& command) {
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

bool read_string(const json::Document& d, const std::string& context,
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

bool read_string_array(const json::Document& d, const std::string& context,
                              const std::string& key, std::vector<std::string>& out,
                              std::string& error, bool allow_empty) {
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

bool read_bool(const json::Document& d, const std::string& context,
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

bool read_integer(const json::Document& value, long long minimum, long long maximum,
                         long long& out) {
    if (!value.is_number() || !std::isfinite(value.num)) return false;
    if (std::floor(value.num) != value.num) return false;
    if (value.num < static_cast<double>(minimum) || value.num > static_cast<double>(maximum))
        return false;
    out = static_cast<long long>(value.num);
    return true;
}

bool parse_pattern_list(const json::Document& d, const std::string& context,
                               const std::string& key, std::vector<std::string>& out,
                               std::string& error, bool outputs) {
    std::vector<std::string> raw;
    if (!read_string_array(d, context, key, raw, error)) return false;
    out.clear();
    std::unordered_set<std::string> seen_patterns;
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
            if (seen_patterns.insert(item).second) out.push_back(item);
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
        if (seen_patterns.insert(stored).second) out.push_back(stored);
        return true;
    };
    for (const auto& item : raw)
        if (!append_pattern(item, true, true)) return false;
    return true;
}

bool parse_task_definition(const std::string& name, const json::Document& value,
                                  TaskDefinition& task, std::string& error) {
    TaskDefinition fresh;
    task = std::move(fresh);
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
        "exclusive", "persistent", "readiness", "services", "envMode", "envAllow",
        "envPassThrough", "secretEnv", "expand", "distributed", "splitTests",
        "dependencyMode", "lockfileInputs", "priority", "capabilities",
        "retries", "retryDelayMs", "restart", "restartDelayMs"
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
    const bool has_split_tests = value.has("splitTests");
    if (!has_split_tests && task.command.empty() == task.script.empty()) {
        error = context + " must declare exactly one of 'command' or 'script'";
        return false;
    }
    if (!task.command.empty() && task.script.empty() && !has_split_tests) {
        if (!has_command_word(task.command)) {
            error = context + " must contain a command";
            return false;
        }
    } else if (!task.command.empty()) {
        if (!has_command_word(task.command)) {
            error = context + " must contain a command";
            return false;
        }
    } else if (!task.script.empty()) {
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
    if (!read_bool(value, context, "persistent", task.persistent, error)) return false;
    if (value.has("distributed")) {
        if (!read_bool(value, context, "distributed", task.distributed_allowed, error)) return false;
    }
    if (value.has("readiness")) {
        const auto& readiness = value["readiness"];
        if (!readiness.is_object()) {
            error = context + " 'readiness' must be an object";
            return false;
        }
        static const std::set<std::string> readiness_keys = {
            "command", "timeoutSeconds", "intervalMs"
        };
        for (const auto& item : readiness.object) {
            if (!readiness_keys.count(item.first)) {
                error = context + " readiness has unknown key '" + item.first + "'";
                return false;
            }
        }
        if (!readiness.has("command")) {
            error = context + " readiness must declare a command";
            return false;
        }
        if (!read_string(readiness, context + " readiness", "command",
                         task.readiness_command, error))
            return false;
        if (!has_command_word(task.readiness_command)) {
            error = context + " readiness command must contain a command";
            return false;
        }
        if (readiness.has("timeoutSeconds")) {
            long long timeout = 0;
            if (!read_integer(readiness["timeoutSeconds"], 1, 86400, timeout)) {
                error = context + " readiness timeoutSeconds must be an integer between 1 and 86400";
                return false;
            }
            task.readiness_timeout_seconds = static_cast<int>(timeout);
        }
        if (readiness.has("intervalMs")) {
            long long interval = 0;
            if (!read_integer(readiness["intervalMs"], 10, 60000, interval)) {
                error = context + " readiness intervalMs must be an integer between 10 and 60000";
                return false;
            }
            task.readiness_interval_ms = static_cast<int>(interval);
        }
        if (!task.persistent) {
            error = context + " 'readiness' is only valid for persistent tasks";
            return false;
        }
    }
    if (!read_string_array(value, context, "services", task.services, error)) return false;
    for (const auto& service : task.services) {
        if (!valid_task_name(service)) {
            error = context + " has an invalid service name";
            return false;
        }
    }
    if (!read_string(value, context, "envMode", task.env_mode, error)) return false;
    if (!task.env_mode.empty() && task.env_mode != "inherit" && task.env_mode != "strict" &&
        task.env_mode != "passthrough") {
        error = context + " envMode must be inherit, strict or passthrough";
        return false;
    }
    if (!read_string_array(value, context, "envAllow", task.env_allow, error)) return false;
    for (const auto& name : task.env_allow) {
        if (name.find('=') != std::string::npos) {
            error = context + " has an invalid envAllow name";
            return false;
        }
    }
    if (!read_string_array(value, context, "envPassThrough", task.env_pass_through, error))
        return false;
    for (const auto& name : task.env_pass_through) {
        if (name.find('=') != std::string::npos) {
            error = context + " has an invalid envPassThrough name";
            return false;
        }
    }
    if (!read_string_array(value, context, "secretEnv", task.env_secret, error)) return false;
    for (const auto& name : task.env_secret) {
        if (name.find('=') != std::string::npos) {
            error = context + " has an invalid secretEnv name";
            return false;
        }
    }
    if (value.has("expand")) {
        const auto& expand = value["expand"];
        if (!expand.is_object()) {
            error = context + " 'expand' must be an object";
            return false;
        }
        static const std::set<std::string> expand_keys = {"items", "fromFiles", "fromJson"};
        for (const auto& item : expand.object) {
            if (!expand_keys.count(item.first)) {
                error = context + " expand has unknown key '" + item.first + "'";
                return false;
            }
        }
        if (!read_string_array(expand, context, "items", task.expand_items, error))
            return false;
        if (!read_string_array(expand, context, "fromFiles", task.expand_from_files, error))
            return false;
        if (!read_string(expand, context, "fromJson", task.expand_from_json, error))
            return false;
        if (!task.expand_from_json.empty()) {
            std::string normalized;
            if (!normalize_relative_pattern(task.expand_from_json, normalized)) {
                error = context + " expand fromJson must be a relative path within the project";
                return false;
            }
            task.expand_from_json = normalized;
        }
        if (task.expand_items.empty() && task.expand_from_files.empty() &&
            task.expand_from_json.empty()) {
            error = context + " expand must declare items, fromFiles or fromJson";
            return false;
        }
        for (const auto& pattern : task.expand_from_files) {
            std::string normalized;
            if (!normalize_relative_pattern(pattern, normalized)) {
                error = context + " expand fromFiles entry '" + pattern +
                        "' must be a relative path within the project";
                return false;
            }
        }
        for (const auto& item : task.expand_items) {
            if (contains_nul(item)) {
                error = context + " expand items cannot contain NUL bytes";
                return false;
            }
        }
        task.expand_enabled = true;
    }
    if (value.has("lockfileInputs")) {
        std::vector<std::string> raw_lockfiles;
        if (!read_string_array(value, context, "lockfileInputs", raw_lockfiles, error))
            return false;
        task.lockfile_inputs.clear();
        std::unordered_set<std::string> seen_lockfiles;
        for (const auto& item : raw_lockfiles) {
            std::string normalized;
            if (!normalize_relative_pattern(item, normalized) || is_private_task_path(normalized)) {
                error = context + " lockfileInputs entry '" + item +
                        "' must be a relative path within the project";
                return false;
            }
            if (seen_lockfiles.insert(normalized).second)
                task.lockfile_inputs.push_back(std::move(normalized));
        }
    }
    if (value.has("priority")) {
        long long priority = 0;
        if (!detail::read_integer(value["priority"], -1000000, 1000000, priority)) {
            error = context + " priority must be an integer between -1000000 and 1000000";
            return false;
        }
        task.priority = static_cast<int>(priority);
    }
    if (!read_string_array(value, context, "capabilities", task.capabilities, error))
        return false;
    if (value.has("retries")) {
        long long retries = 0;
        if (!detail::read_integer(value["retries"], 0, 100, retries)) {
            error = context + " retries must be an integer between 0 and 100";
            return false;
        }
        task.retries = static_cast<int>(retries);
    }
    if (value.has("retryDelayMs")) {
        long long delay = 0;
        if (!detail::read_integer(value["retryDelayMs"], 0, 60000, delay)) {
            error = context + " retryDelayMs must be an integer between 0 and 60000";
            return false;
        }
        task.retry_delay_ms = static_cast<int>(delay);
    }
    if (value.has("dependencyMode")) {
        if (!read_string(value, context, "dependencyMode", task.dependency_mode, error))
            return false;
        if (task.dependency_mode != "declared" && task.dependency_mode != "audit" &&
            task.dependency_mode != "strict" && task.dependency_mode != "observed") {
            error = context + " dependencyMode must be declared, audit, strict or observed";
            return false;
        }
    }
    if (value.has("restart")) {
        if (!read_string(value, context, "restart", task.restart_policy, error)) return false;
        if (task.restart_policy != "always" && task.restart_policy != "on-failure" &&
            task.restart_policy != "never") {
            error = context + " restart must be always, on-failure or never";
            return false;
        }
    }
    if (value.has("restartDelayMs")) {
        long long delay = 0;
        if (!detail::read_integer(value["restartDelayMs"], 0, 60000, delay)) {
            error = context + " restartDelayMs must be an integer between 0 and 60000";
            return false;
        }
        task.restart_delay_ms = static_cast<int>(delay);
    }
    if (value.has("splitTests")) {
        const auto& split = value["splitTests"];
        if (!split.is_object()) {
            error = context + " 'splitTests' must be an object";
            return false;
        }
        static const std::set<std::string> split_keys = {
            "framework", "patterns", "items", "command", "inputs", "outputs",
            "junit", "json", "junitAggregate", "jsonAggregate",
            "retries", "retryDelayMs"
        };
        for (const auto& item : split.object)
            if (!split_keys.count(item.first)) {
                error = context + " splitTests has unknown key '" + item.first + "'";
                return false;
            }
        if (!split.has("framework") || !split["framework"].is_string()) {
            error = context + " splitTests must declare a framework";
            return false;
        }
        task.split_tests_framework = split["framework"].string;
        static const std::set<std::string> frameworks = {
            "pytest", "jest", "vitest", "playwright", "cargo", "ctest", "gtest", "dotnet"
        };
        if (!frameworks.count(task.split_tests_framework)) {
            error = context + " splitTests framework '" + task.split_tests_framework +
                    "' is not supported";
            return false;
        }
        if (!read_string_array(split, context + " splitTests", "patterns",
                               task.split_tests_patterns, error)) return false;
        if (!read_string_array(split, context + " splitTests", "items",
                               task.split_tests_items, error)) return false;
        if (!read_string(split, context + " splitTests", "command",
                         task.split_tests_command, error)) return false;
        if (!read_string_array(split, context + " splitTests", "inputs",
                               task.split_tests_inputs, error)) return false;
        if (!read_string_array(split, context + " splitTests", "outputs",
                               task.split_tests_outputs, error)) return false;
        if (!read_string(split, context + " splitTests", "junit",
                         task.split_junit_template, error)) return false;
        if (!read_string(split, context + " splitTests", "json",
                         task.split_json_template, error)) return false;
        if (!read_string(split, context + " splitTests", "junitAggregate",
                         task.split_aggregate_junit, error)) return false;
        if (!read_string(split, context + " splitTests", "jsonAggregate",
                         task.split_aggregate_json, error)) return false;
        if (split.has("retries")) {
            long long retries = 0;
            if (!detail::read_integer(split["retries"], 0, 100, retries)) {
                error = context + " splitTests retries must be an integer between 0 and 100";
                return false;
            }
            task.retries = static_cast<int>(retries);
        }
        if (split.has("retryDelayMs")) {
            long long delay = 0;
            if (!detail::read_integer(split["retryDelayMs"], 0, 60000, delay)) {
                error = context + " splitTests retryDelayMs must be an integer between 0 and 60000";
                return false;
            }
            task.retry_delay_ms = static_cast<int>(delay);
        }
        for (auto& pattern : task.split_tests_patterns) {
            std::string normalized;
            const bool excluded = pattern_is_exclusion(pattern);
            if (!normalize_relative_pattern(pattern_body(pattern), normalized)) {
                error = context + " splitTests pattern '" + pattern +
                        "' must be a relative path within the project";
                return false;
            }
            pattern = (excluded ? "!" : "") + normalized;
        }
        if (!task.split_tests_command.empty() && !has_command_word(task.split_tests_command)) {
            error = context + " splitTests command must contain a command";
            return false;
        }
        task.split_tests_enabled = true;
    }
    if (task.persistent && task.cache) {
        error = context + " persistent services cannot enable result caching";
        return false;
    }
    return true;
}

bool parse_string_table(const json::Document* table, const std::string& label,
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

bool expand_pattern_sets(std::map<std::string, std::vector<std::string>>& sets,
                                const std::string& label, std::string& error) {
    std::map<std::string, std::vector<std::string>> memo;
    std::map<std::string, int> state;
    auto expand_one = [&](const std::string& name, std::vector<std::string>& out,
                          auto& self) -> bool {
        const auto known = state.find(name);
        if (known != state.end()) {
            if (known->second == 1) {
                error = label + " contains a cyclic reference involving '" + name + "'";
                return false;
            }
            out = memo.at(name);
            return true;
        }
        auto found = sets.find(name);
        if (found == sets.end()) {
            error = label + " references unknown set '" + name + "'";
            return false;
        }
        state[name] = 1;
        std::vector<std::string> result;
        std::unordered_set<std::string> seen_values;
        for (const auto& item : found->second) {
            if (item.size() > 1 && item.front() == '@') {
                const std::string ref = item.substr(1);
                std::vector<std::string> nested;
                if (!self(ref, nested, self)) return false;
                for (const auto& nested_item : nested)
                    if (seen_values.insert(nested_item).second)
                        result.push_back(nested_item);
            } else if (seen_values.insert(item).second) {
                result.push_back(item);
            }
        }
        state[name] = 2;
        memo[name] = result;
        out = std::move(result);
        return true;
    };
    std::map<std::string, std::vector<std::string>> expanded;
    for (const auto& entry : sets) {
        std::vector<std::string> values;
        if (!expand_one(entry.first, values, expand_one)) return false;
        expanded[entry.first] = std::move(values);
    }
    sets = std::move(expanded);
    return true;
}

bool resolve_task_pattern_sets(std::map<std::string, TaskDefinition>& tasks,
                                      const std::map<std::string, std::vector<std::string>>& input_sets,
                                      const std::map<std::string, std::vector<std::string>>& output_sets,
                                      std::string& error) {
    auto resolve = [&](std::vector<std::string>& patterns, const std::string& context,
                       const std::string& key, bool outputs) -> bool {
        if (patterns.empty()) return true;
        std::vector<std::string> result;
        std::unordered_set<std::string> seen_result;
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
                    if (seen_result.insert(pattern).second)
                        result.push_back(pattern);
                }
            } else if (seen_result.insert(item).second) {
                result.push_back(item);
            }
        }
        patterns = std::move(result);
        return true;
    };
    auto validate = [&](std::vector<std::string>& patterns, const std::string& context,
                        const std::string& key, bool outputs) -> bool {
        if (patterns.empty()) return true;
        std::vector<std::string> normalized_patterns;
        std::unordered_set<std::string> seen_normalized;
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
            if (seen_normalized.insert(stored).second)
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

bool parse_toolchains(const json::Document* table,
                             std::map<std::string, ToolchainDefinition>& out,
                             std::string& error) {
    out.clear();
    if (table == nullptr) return true;
    if (!table->is_object()) {
        error = "toolchains must be an object mapping names to toolchain objects";
        return false;
    }
    static const std::set<std::string> allowed = {
        "command", "cwd", "inputs", "envInputs", "externalInputs", "persistent",
        "required", "expect"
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
        if (!read_bool(value, context, "required", def.required, error)) return false;
        if (!read_string(value, context, "expect", def.expect_pattern, error)) return false;
        if (!def.expect_pattern.empty()) {
            try { std::regex compiled(def.expect_pattern); (void)compiled; }
            catch (const std::regex_error&) {
                error = context + " expect is not a valid regular expression";
                return false;
            }
        }
        out[def.name] = std::move(def);
    }
    return true;
}

bool parse_external_inputs(const json::Document* table,
                                  std::map<std::string, ExternalInputDefinition>& out,
                                  std::string& error) {
    out.clear();
    if (table == nullptr) return true;
    if (!table->is_object()) {
        error = "externalInputs must be an object mapping names to external input objects";
        return false;
    }
    static const std::set<std::string> allowed = {
        "path", "inputs", "envInputs", "portable", "allowMissing", "manifest", "manifestTrust"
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
        if (!read_string(value, context, "manifest", def.manifest, error)) return false;
        if (!def.manifest.empty() && contains_nul(def.manifest)) {
            error = context + " manifest path cannot contain NUL bytes";
            return false;
        }
        if (!read_string(value, context, "manifestTrust", def.manifest_trust, error)) return false;
        if (def.manifest_trust.empty()) def.manifest_trust = "validate";
        if (def.manifest_trust != "validate" && def.manifest_trust != "declared") {
            error = context + " manifestTrust must be 'validate' or 'declared'";
            return false;
        }
        if (def.manifest.empty() && value.has("manifestTrust")) {
            error = context + " manifestTrust requires manifest";
            return false;
        }
        out[def.name] = std::move(def);
    }
    return true;
}

bool parse_resource_capacities(const json::Document* table,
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

bool parse_workspace_config(const json::Document* value, WorkspaceConfig& workspace,
                                   std::string& error) {
    workspace = WorkspaceConfig{};
    if (value == nullptr) return true;
    if (!value->is_object()) {
        error = "workspace must be an object";
        return false;
    }
    static const std::set<std::string> allowed = {
        "projects", "tasks", "adapter", "adapters", "packageScripts", "projectFile",
        "resources", "boundaries", "projectCyclePolicy", "allowProjectCycles",
        "sourceBoundaries"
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
    static const std::set<std::string> adapters = {
        "js", "rust", "cargo", "python", "uv", "go", "cmake", "dotnet", "maven",
        "gradle", "sbt", "sphinx", "mkdocs", "doxygen", "auto"
    };
    auto valid_adapter_name = [&](const std::string& name) {
        if (adapters.count(name)) return true;
        if (name.empty()) return false;
        for (unsigned char c : name)
            if (!(std::isalnum(c) || c == '-' || c == '_' || c == '.')) return false;
        return true;
    };
    if (!workspace.adapter.empty() && !valid_adapter_name(workspace.adapter)) {
        error = "workspace adapter '" + workspace.adapter + "' is not supported";
        return false;
    }
    if (value->has("adapters")) {
        std::vector<std::string> listed;
        if (!read_string_array(*value, "workspace", "adapters", listed, error)) return false;
        for (const auto& name : listed) {
            if (!valid_adapter_name(name)) {
                error = "workspace adapter '" + name + "' is not supported";
                return false;
            }
            if (workspace.adapter.empty()) workspace.adapter = name;
            else if (workspace.adapter != name) workspace.auto_adapters = true;
        }
    }
    if (workspace.adapter == "auto") workspace.auto_adapters = true;
    if (workspace.project_patterns.empty() && workspace.adapter.empty()) {
        error = "workspace must declare at least one project path or pattern";
        return false;
    }
    if (value->has("projectCyclePolicy")) {
        if (!read_string(*value, "workspace", "projectCyclePolicy",
                         workspace.project_cycle_policy, error))
            return false;
        if (workspace.project_cycle_policy != "error" &&
            workspace.project_cycle_policy != "allow") {
            error = "workspace projectCyclePolicy must be 'error' or 'allow'";
            return false;
        }
    }
    if (value->has("allowProjectCycles")) {
        bool allow = false;
        if (!read_bool(*value, "workspace", "allowProjectCycles", allow, error)) return false;
        workspace.project_cycle_policy = allow ? "allow" : "error";
    }
    if (value->has("boundaries")) {
        const auto& boundaries = (*value)["boundaries"];
        const json::Document* rules_doc = nullptr;
        if (boundaries.is_array()) rules_doc = &boundaries;
        else if (boundaries.is_object() && boundaries.has("rules") &&
                 boundaries["rules"].is_array()) rules_doc = &boundaries["rules"];
        else {
            error = "workspace boundaries must be an array or an object with a rules array";
            return false;
        }
        for (const auto& rule_doc : rules_doc->array) {
            if (!rule_doc.is_object() || !rule_doc.has("from") ||
                !rule_doc["from"].is_string() || rule_doc["from"].string.empty()) {
                error = "workspace boundary rule must declare a non-empty 'from' tag pattern";
                return false;
            }
            BoundaryRule rule;
            rule.from_tag = rule_doc["from"].string;
            for (const auto& item : rule_doc.object) {
                if (item.first == "from") continue;
                if (item.first == "allow") {
                    if (!item.second.is_array()) {
                        error = "boundary rule 'allow' must be an array of tag patterns";
                        return false;
                    }
                    for (const auto& entry : item.second.array) {
                        if (!entry.is_string() || entry.string.empty()) {
                            error = "boundary rule allow entries must be non-empty strings";
                            return false;
                        }
                        rule.allow_tags.push_back(entry.string);
                    }
                } else if (item.first == "disallow") {
                    if (!item.second.is_array()) {
                        error = "boundary rule 'disallow' must be an array of tag patterns";
                        return false;
                    }
                    for (const auto& entry : item.second.array) {
                        if (!entry.is_string() || entry.string.empty()) {
                            error = "boundary rule disallow entries must be non-empty strings";
                            return false;
                        }
                        rule.disallow_tags.push_back(entry.string);
                    }
                } else if (item.first == "message") {
                    if (!item.second.is_string()) {
                        error = "boundary rule message must be a string";
                        return false;
                    }
                    rule.message = item.second.string;
                } else {
                    error = "boundary rule has unknown key '" + item.first + "'";
                    return false;
                }
            }
            workspace.boundaries.push_back(std::move(rule));
        }
    }
    if (value->has("sourceBoundaries")) {
        if (!read_bool(*value, "workspace", "sourceBoundaries", workspace.source_boundaries,
                       error)) return false;
    } else if (!workspace.boundaries.empty()) {
        workspace.source_boundaries = true;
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

bool parse_project_task_config(const json::Document& document, const json::Document& value,
                               ::Config& config, std::string& error) {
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
    if (!parse_string_table(input_sets_doc, "inputSets", config.input_sets, error) ||
        !parse_string_table(output_sets_doc, "outputSets", config.output_sets, error) ||
        !expand_pattern_sets(config.input_sets, "inputSets", error) ||
        !expand_pattern_sets(config.output_sets, "outputSets", error)) {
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
                if (body.empty() || !normalize_relative_pattern(body, normalized)) {
                    error = std::string(label) + " '" + set_entry.first + "' entry '" + item +
                            "' must be a relative path within the project";
                    return false;
                }
                if (outputs && is_private_task_path(normalized)) {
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
        !resolve_task_pattern_sets(config.tasks, config.input_sets, config.output_sets, error) ||
        !parse_toolchains(toolchains_doc, config.toolchains, error) ||
        !parse_external_inputs(external_doc, config.external_inputs, error) ||
        !parse_workspace_config(workspace_doc, config.workspace, error) ||
        !parse_resource_capacities(resources_doc, config.resource_capacities, error)) {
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
            if (!parse_resource_capacities(
                    &(*workspace_doc)["resources"], config.workspace_resource_capacities, error))
                return false;
        }
        if (!resolve_task_pattern_sets(
                config.workspace.tasks, config.input_sets, config.output_sets, error))
            return false;
    }
    auto validate_named_resources = [&](const std::map<std::string, TaskDefinition>& table) -> bool {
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

    return true;
}

} // namespace detail

bool parse_task_table(const json::Document& table,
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
        tasks.emplace(name, std::move(task));
    }
    return true;
}

} // namespace nift::tasks
