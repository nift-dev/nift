#pragma once
#include <algorithm>
#include <cctype>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace nift::tasks {

struct ToolchainDefinition {
    std::string name;
    std::string command;
    std::string cwd;
    std::vector<std::string> inputs;
    std::vector<std::string> env_inputs;
    std::vector<std::string> external_inputs;
    bool persistent = false;
    bool required = false;
    std::string expect_pattern;
};

struct ExternalInputDefinition {
    std::string name;
    std::string path;
    std::vector<std::string> inputs;
    std::vector<std::string> env_inputs;
    bool portable = true;
    bool allow_missing = false;
    std::string manifest;
    std::string manifest_trust = "validate";
};

struct TaskResources {
    int cpu = 1;
    long long memory_mb = 0;
    std::map<std::string, long long> named;
};

struct TaskDefinition {
    std::string name;
    std::string command;
    std::string script;
    std::vector<std::string> depends_on;
    std::vector<std::string> depends_on_content;
    std::vector<std::string> inputs;
    std::vector<std::string> outputs;
    std::string cwd;
    std::vector<std::string> args;
    std::map<std::string, std::string> env;
    std::vector<std::string> env_inputs;
    bool cache = false;
    bool cache_explicit = false;
    bool portable = true;
    std::string description;
    std::vector<std::string> toolchain;
    std::vector<std::string> toolchain_refs;
    std::vector<std::string> external_inputs;
    std::vector<std::string> lockfile_inputs;
    std::vector<std::string> exclusive_resources;
    TaskResources resources;
    // v4.26 round 2: persistent services, strict environments and expansion.
    bool persistent = false;
    std::string restart_policy = "on-failure";
    int restart_delay_ms = 0;
    std::string readiness_command;
    int readiness_timeout_seconds = 30;
    int readiness_interval_ms = 100;
    std::vector<std::string> services;
    std::string env_mode;                 // "", inherit, strict, passthrough
    std::vector<std::string> env_allow;
    std::vector<std::string> env_pass_through;
    std::vector<std::string> env_secret;
    bool expand_enabled = false;
    std::vector<std::string> expand_items;
    std::vector<std::string> expand_from_files;
    std::string expand_from_json;
    bool split_tests_enabled = false;
    std::string split_tests_framework;
    std::vector<std::string> split_tests_patterns;
    std::vector<std::string> split_tests_items;
    std::string split_tests_command;
    std::vector<std::string> split_tests_inputs;
    std::vector<std::string> split_tests_outputs;
    bool aggregate_only = false;
    int retries = 0;
    int retry_delay_ms = 0;
    std::string split_junit_template;
    std::string split_json_template;
    std::string split_aggregate_junit;
    std::string split_aggregate_json;
    std::string split_parent;
    std::string split_item;
    bool distributed_allowed = true;
    int priority = 0;
    std::vector<std::string> capabilities;
    std::string dependency_mode = "declared";
    // Workspace expansion metadata (never part of the task fingerprint).
    std::string project_id;
    std::string project_path;

    bool is_script() const { return !script.empty(); }
    bool has_command() const { return !command.empty(); }
};

struct WorkspaceProject {
    std::string id;
    std::string path;
    std::vector<std::string> dependency_ids;
    std::string metadata_file;
    std::vector<std::string> tags;
    std::string visibility = "public";
    std::string package_name;
    std::vector<std::string> dependency_names;
};

struct BoundaryRule {
    std::string from_tag;
    std::vector<std::string> allow_tags;
    std::vector<std::string> disallow_tags;
    std::string message;
};

struct WorkspaceConfig {
    bool enabled = false;
    std::vector<std::string> project_patterns;
    std::map<std::string, TaskDefinition> tasks;
    std::string adapter;
    bool package_scripts = false;
    std::string project_file = ".nift/project.json";
    std::vector<BoundaryRule> boundaries;
    std::string project_cycle_policy = "error";
    bool auto_adapters = false;
    bool source_boundaries = false;
};


inline bool valid_task_name(const std::string& name) {
    if (name.empty()) return false;
    return std::none_of(name.begin(), name.end(), [](unsigned char c) {
        return c < 0x20 || c == 0x7f;
    });
}

// Normalise a project-relative file or pattern. Backslashes become '/',
// repeated and '.' segments are collapsed, and any absolute path, drive-qualified
// path or parent segment is rejected.
inline bool normalize_relative_pattern(const std::string& input, std::string& output) {
    if (input.empty() || input.find('\0') != std::string::npos) return false;
    if (input.front() == '/' || input.front() == '\\') return false;
    if (input.size() >= 2 && std::isalpha(static_cast<unsigned char>(input[0])) && input[1] == ':')
        return false;
    std::string normalized;
    std::size_t start = 0;
    while (start <= input.size()) {
        const std::size_t slash = input.find_first_of("/\\", start);
        const std::size_t end = slash == std::string::npos ? input.size() : slash;
        const std::string segment = input.substr(start, end - start);
        if (!segment.empty() && segment != ".") {
            if (segment == "..") return false;
            if (segment.front() == ' ' || segment.back() == ' ' || segment.back() == '.' ||
                segment.find(':') != std::string::npos) return false;
            for (unsigned char c : segment)
                if (c < 0x20 || c == 0x7f) return false;
#ifdef _WIN32
            std::string base = segment;
            const std::size_t dot = base.find('.');
            if (dot != std::string::npos) base.resize(dot);
            std::transform(base.begin(), base.end(), base.begin(),
                           [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            static const std::set<std::string> reserved = {
                "con", "prn", "aux", "nul",
                "com1", "com2", "com3", "com4", "com5", "com6", "com7", "com8", "com9",
                "lpt1", "lpt2", "lpt3", "lpt4", "lpt5", "lpt6", "lpt7", "lpt8", "lpt9"};
            if (reserved.count(base)) return false;
#endif
            if (!normalized.empty()) normalized.push_back('/');
            normalized += segment;
        }
        if (slash == std::string::npos) break;
        start = slash + 1;
    }
    if (normalized.empty()) return false;
    output = std::move(normalized);
    return true;
}

inline bool pattern_is_exclusion(const std::string& pattern) {
    return pattern.size() > 1 && pattern.front() == '!';
}

inline std::string pattern_body(const std::string& pattern) {
    return pattern_is_exclusion(pattern) ? pattern.substr(1) : pattern;
}

inline bool valid_resource_name(const std::string& name) {
    if (name.empty() || name == "cpu" || name == "cpuSlots" || name == "memoryMb" || name == "memoryMB")
        return false;
    for (unsigned char c : name) {
        if (!(std::isalnum(c) || c == '_' || c == '-' || c == '.')) return false;
    }
    return true;
}

inline bool is_private_task_path(const std::string& normalized) {
#ifdef _WIN32
    std::string lower = normalized;
    std::transform(lower.begin(), lower.end(), lower.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    const std::string& value = lower;
#else
    const std::string& value = normalized;
#endif
    return value == ".nift" || value.rfind(".nift/", 0) == 0 ||
           value == ".git" || value.rfind(".git/", 0) == 0;
}

} // namespace nift::tasks
