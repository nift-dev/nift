#pragma once
#include <algorithm>
#include <cctype>
#include <map>
#include <string>
#include <vector>

namespace nift::tasks {

struct TaskResources {
    int cpu = 1;
    long long memory_mb = 0;
};

struct TaskDefinition {
    std::string name;
    std::string command;
    std::string script;
    std::vector<std::string> depends_on;
    std::vector<std::string> inputs;
    std::vector<std::string> outputs;
    std::string cwd;
    std::vector<std::string> args;
    std::map<std::string, std::string> env;
    std::vector<std::string> env_inputs;
    bool cache = false;
    bool portable = true;
    std::string description;
    std::vector<std::string> toolchain;
    TaskResources resources;

    bool is_script() const { return !script.empty(); }
    bool has_command() const { return !command.empty(); }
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

inline bool is_private_task_path(const std::string& normalized) {
    return normalized == ".nift" || normalized.rfind(".nift/", 0) == 0 ||
           normalized == ".git" || normalized.rfind(".git/", 0) == 0;
}

} // namespace nift::tasks
