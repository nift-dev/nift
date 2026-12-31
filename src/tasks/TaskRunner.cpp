#include "TaskRunner.h"
#include "TaskCache.h"
#include "TaskFiles.h"
#include "TaskModel.h"
#include "TaskWorkspace.h"
#include "TaskRemote.h"

#include "BuildCancel.h"
#include "Console.h"
#include "FileSystem.h"
#include "JsonFile.h"
#include "Proc.h"
#include "ProjectOwnership.h"
#include "ProjectRead.h"
#include "Sha256.h"
#include "Types.h"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cmath>
#include <cstdlib>
#include <limits>
#include <deque>
#include <fstream>
#include <iostream>
#include <map>
#include <mutex>
#include <set>
#include <sstream>
#include <thread>
#include <unordered_map>

#ifndef _WIN32
#include <limits.h>
#include <unistd.h>
#else
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif
#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif
#ifdef __FreeBSD__
#include <sys/sysctl.h>
#endif

namespace fs = std::filesystem;

namespace nift::tasks {

namespace {

constexpr char kTaskStackSeparator = '\x1f';
constexpr std::size_t kLogCaptureLimit = 64 * 1024;
std::atomic<unsigned long long> runner_temp_counter{0};

using Clock = std::chrono::steady_clock;

long long elapsed_ms(Clock::time_point start) {
    return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start).count();
}

long long unix_seconds() {
    return std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
}

long long unix_nanoseconds() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
}

std::string sha256_text(const std::string& text) {
    return nift::crypto::sha256_hex(nift::crypto::sha256_bytes(text.data(), text.size()));
}

class DigestWriter {
public:
    explicit DigestWriter(const std::string& domain) { update_field(domain); }
    void update(const void* data, std::size_t size) { hasher_.update(data, size); }
    void field(const std::string& label, const std::string& value) {
        update_field(label);
        update_field(value);
    }
    void field_u64(const std::string& label, std::uint64_t value) {
        update_field(label);
        unsigned char encoded[8];
        for (int i = 0; i < 8; ++i)
            encoded[i] = static_cast<unsigned char>((value >> (i * 8)) & 0xffu);
        update(encoded, sizeof encoded);
    }
    void update_field(const std::string& value) {
        const std::uint64_t size = value.size();
        unsigned char encoded[8];
        for (int i = 0; i < 8; ++i)
            encoded[i] = static_cast<unsigned char>((size >> (i * 8)) & 0xffu);
        update(encoded, sizeof encoded);
        if (!value.empty()) update(value.data(), value.size());
    }
    std::string hex() noexcept { return nift::crypto::sha256_hex(hasher_.finish()); }
private:
    nift::crypto::Sha256 hasher_;
};

struct Reason {
    std::string type;
    std::string path;
    std::string name;
    std::string message;
};

struct TaskReport {
    std::string task;
    std::string status;
    std::string source;
    std::string action;
    std::string cache_key;
    std::string error;
    std::string stdout_log;
    std::string stderr_log;
    bool stdout_truncated = false;
    bool stderr_truncated = false;
    bool cacheable = false;
    bool success = false;
    int exit_code = 0;
    long long duration_ms = 0;
    long long original_duration_ms = 0;
    long long estimated_saved_ms = 0;
    long long artifacts_restored = 0;
    long long bytes_read = 0;
    long long bytes_written = 0;
    long long queue_ms = 0;
    long long started_ms = 0;
    long long finished_ms = 0;
    long long hashing_ms = 0;
    long long toolchain_ms = 0;
    long long input_ms = 0;
    long long collect_ms = 0;
    long long execute_ms = 0;
    long long cache_lookup_ms = 0;
    long long remote_lookup_ms = 0;
    long long restore_ms = 0;
    long long publish_ms = 0;
    long long remote_publish_ms = 0;
    long long bytes_downloaded = 0;
    long long bytes_uploaded = 0;
    bool remote_hit = false;
    bool remote_publish_conflict = false;
    std::vector<std::string> dependencies;
    std::vector<Reason> reasons;
};

struct EvalResult {
    TaskReport report;
    std::string result_fingerprint;
    std::string content_fingerprint;
    bool success = false;
};

struct Fingerprint {
    std::string key;
    std::string platform;
    std::string cwd;
    std::string command_sha;
    std::string script_sha;
    std::string script_content_sha;
    std::string args_sha;
    std::string config_sha;
    std::map<std::string, std::string> env_hashes;
    std::map<std::string, std::string> env_input_hashes;
    std::map<std::string, std::string> toolchain_hashes;
    std::map<std::string, std::string> external_hashes;
    std::map<std::string, std::string> dependencies;
    std::map<std::string, std::string> content_dependencies;
    std::map<std::string, InputEntry> inputs;
    std::uint64_t hashed_bytes = 0;
};

struct RunOptions {
    bool force = false;
    bool affected = false;
    bool all_projects = false;
    std::vector<std::string> project_filters;
    std::string affected_base;
    std::string affected_head;
    bool affected_staged = false;
    bool affected_unstaged = false;
    std::string changed_files_path;
    bool profile = false;
    std::string profile_path;
    std::string trace_path;
    std::string cache_policy;
    bool dry_run = false;
    bool explain = false;
    bool json = false;
    bool no_cache = false;
    bool keep_going = false;
    bool fail_fast = true;
    bool list_only = false;
    bool graph_only = false;
    bool roots_mode = false;
    int workers = 0;
    std::string cache_dir_override;
    std::vector<std::string> roots;
    std::vector<std::string> forwarded;
};

struct GraphNode {
    std::string name;
    const TaskDefinition* definition = nullptr;
    std::vector<std::string> deps;
    std::vector<std::string> content_deps;
    std::vector<std::string> dependents;
    std::vector<std::string> forwarded;
    std::string parent;
    bool is_root = false;
};

bool parse_positive_int(const std::string& text, int minimum, int maximum, int& out) {
    if (text.empty()) return false;
    try {
        std::size_t used = 0;
        const long long value = std::stoll(text, &used);
        if (used != text.size() || value < minimum || value > maximum) return false;
        out = static_cast<int>(value);
        return true;
    } catch (...) {
        return false;
    }
}

bool parse_nonnegative_long(const std::string& text, long long& out) {
    if (text.empty()) return false;
    try {
        std::size_t used = 0;
        const long long value = std::stoll(text, &used);
        if (used != text.size() || value < 0) return false;
        out = value;
        return true;
    } catch (...) {
        return false;
    }
}

fs::path find_project_root(bool require_tasks) {
    std::error_code error;
    fs::path path = fs::absolute(fs::current_path(), error);
    if (error) return {};
    while (true) {
        const bool has_config = filesystem::path_exists(path / ".nift/config.json");
        const bool has_tracked = filesystem::path_exists(path / ".nift/tracked.json");
        if (has_config && has_tracked) return path;
        if (has_config) {
            Config config;
            std::string config_error;
            if (!project_read::load_config(path, config, config_error)) return path;
            if (!require_tasks || config.tasks_only || !config.tasks.empty()) return path;
        }
        const fs::path parent = path.parent_path();
        if (parent == path) return {};
        path = parent;
    }
}

#ifdef _WIN32
std::string task_cmd_quote(const std::string& word) { return "\"" + word + "\""; }

bool task_cmd_argument_safe(const std::string& word) {
    for (unsigned char c : word)
        if (c == '"' || c == '%' || c == '!' || c == '\0' || c == '\r' || c == '\n') return false;
    return word.empty() || word.back() != '\\';
}
#endif

#ifndef _WIN32
std::string task_shell_quote(const std::string& word) {
    std::string out = "'";
    for (char c : word) {
        if (c == '\'') out += "'\\''";
        else out += c;
    }
    out += '\'';
    return out;
}
#endif

bool task_command_simple(const std::string& command) {
    if (command.find_first_not_of(" \t\r\n") == std::string::npos) return false;
    bool quote_s = false, quote_d = false, slash = false, backtick = false, comment = false;
    int parens = 0, braces = 0;
    bool word_start = true;
    for (std::size_t i = 0; i < command.size(); ++i) {
        const char c = command[i];
        if (comment) {
            if (c == '\n') return false;
            continue;
        }
        if (slash) { slash = false; word_start = false; continue; }
        if (quote_s) { if (c == '\'') quote_s = false; continue; }
        if (quote_d) {
            if (c == '\\') slash = true;
            else if (c == '"') quote_d = false;
            else if (c == '`' || c == '$') return false;
            continue;
        }
        if (c == '\\') { slash = true; word_start = false; continue; }
        if (c == '\'') { quote_s = true; word_start = false; continue; }
        if (c == '"') { quote_d = true; word_start = false; continue; }
        if (c == '`' || c == '$') return false;
        if (c == '#' && word_start) return false;
        if (c == ')' && parens > 0) { --parens; word_start = false; continue; }
        if (c == '}' && braces > 0) { --braces; word_start = false; continue; }
        if (std::string(";|&<>()").find(c) != std::string::npos || c == '\n') return false;
        word_start = std::isspace(static_cast<unsigned char>(c));
    }
    return !quote_s && !quote_d && !slash && !backtick && !comment && parens == 0 && braces == 0;
}

std::vector<std::string> task_stack() {
    std::vector<std::string> entries;
    const char* env = std::getenv("NIFT_TASK_STACK");
    if (env == nullptr) return entries;
    std::string stack(env);
    std::size_t start = 0;
    while (start <= stack.size()) {
        const std::size_t end = stack.find('\n', start);
        const std::string item = stack.substr(start, end == std::string::npos ? std::string::npos : end - start);
        if (!item.empty()) entries.push_back(item);
        if (end == std::string::npos) break;
        start = end + 1;
    }
    return entries;
}

std::string task_display_name(const std::string& entry) {
    const std::size_t at = entry.find(kTaskStackSeparator);
    return at == std::string::npos ? entry : entry.substr(at + 1);
}

std::string task_identity(const fs::path& root, const std::string& name) {
    return root.lexically_normal().generic_string() + kTaskStackSeparator + name;
}

bool append_command_arguments(const std::string& task_name, std::string& command,
                              const std::vector<std::string>& args,
                              ProcessSpec& spec, bool& positional, std::string& error) {
    positional = false;
#ifdef _WIN32
    (void)spec;
    if (args.empty()) return true;
    const bool simple = task_command_simple(command);
    if (!simple) {
        error = "cannot forward arguments to task '" + task_name +
                "' on Windows: the command is not a single simple command";
        return false;
    }
    for (const auto& arg : args) {
        if (!task_cmd_argument_safe(arg)) {
            error = "cannot forward this argument on Windows: it contains an unsafe quote, "
                    "percent, bang or line break";
            return false;
        }
        command += " " + task_cmd_quote(arg);
    }
#else
    (void)task_name;
    (void)error;
    if (args.empty()) return true;
    const bool simple = task_command_simple(command);
    if (simple) {
        for (const auto& arg : args) command += " " + task_shell_quote(arg);
    } else {
        positional = true;
        spec.args.push_back("nift-task");
        spec.args.insert(spec.args.end(), args.begin(), args.end());
    }
#endif
    return true;
}

std::string resolve_self_executable(const char* argv0) {
#ifdef _WIN32
    wchar_t buffer[32768];
    const DWORD length = GetModuleFileNameW(nullptr, buffer, 32768);
    if (length > 0 && length < 32768) return fs::path(std::wstring(buffer, length)).string();
#elif defined(__linux__)
    char buffer[PATH_MAX + 1];
    const ssize_t length = ::readlink("/proc/self/exe", buffer, PATH_MAX);
    if (length > 0) return std::string(buffer, static_cast<std::size_t>(length));
#elif defined(__APPLE__)
    uint32_t size = 0;
    _NSGetExecutablePath(nullptr, &size);
    std::vector<char> buffer(size + 1);
    if (_NSGetExecutablePath(buffer.data(), &size) == 0) {
        std::error_code ec;
        const fs::path resolved = fs::weakly_canonical(buffer.data(), ec);
        if (!ec) return resolved.generic_string();
        return buffer.data();
    }
#elif defined(__FreeBSD__)
    int mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_PATHNAME, -1};
    char buffer[PATH_MAX + 1];
    std::size_t size = sizeof(buffer) - 1;
    if (::sysctl(mib, 4, buffer, &size, nullptr, 0) == 0 && size > 0) {
        buffer[size] = '\0';
        return buffer;
    }
#endif
    if (argv0 != nullptr) {
        std::error_code ec;
        const fs::path absolute = fs::absolute(argv0, ec);
        if (!ec && filesystem::file_exists(absolute)) return absolute.lexically_normal().generic_string();
        std::string resolved;
        if (nift_find_executable(argv0, resolved)) return resolved;
        return argv0;
    }
    return "nift";
}

fs::path state_path(const fs::path& root, const std::string& task_name) {
    return root / ".nift" / "tasks" / "state" / (sha256_text(task_name) + ".json");
}

json::Document output_entry_to_json(const OutputEntry& entry, bool include_mtime) {
    json::Document d = json::Document::make_object();
    d["path"] = entry.path;
    d["type"] = entry.type;
    if (entry.type == "file") {
        d["size"] = static_cast<double>(entry.size);
        d["sha256"] = entry.sha256;
        d["mode"] = static_cast<double>(entry.mode);
    } else if (entry.type == "symlink") {
        d["link"] = entry.link_target;
        d["linkDirectory"] = entry.link_directory;
    }
    if (include_mtime && !entry.local_mtime.empty()) d["mtime"] = entry.local_mtime;
    return d;
}

bool state_integer_in_range(const json::Document& value, double low, double high) {
    if (!value.is_number()) return false;
    const double number = value.num;
    return std::isfinite(number) && std::floor(number) == number &&
           number >= low && number <= high;
}

bool output_entry_from_json(const json::Document& d, OutputEntry& entry) {
    if (!d.is_object() || !d.has("path") || !d.has("type") ||
        !d["path"].is_string() || !d["type"].is_string()) return false;
    entry = OutputEntry{};
    entry.path = d["path"].string;
    entry.type = d["type"].string;
    std::string normalized_path;
    if (!normalize_relative_pattern(entry.path, normalized_path) ||
        normalized_path != entry.path || is_private_task_path(entry.path) ||
        entry.path.find(".nift-task-restore-") != std::string::npos) return false;
    if (entry.type == "file") {
        const double max_u64 = static_cast<double>(std::numeric_limits<std::uint64_t>::max());
        if (!d.has("size") || !state_integer_in_range(d["size"], 0.0, max_u64) ||
            !d.has("sha256") || !d["sha256"].is_string()) return false;
        entry.size = static_cast<std::uint64_t>(d["size"].num);
        entry.sha256 = d["sha256"].string;
        if (!d.has("mode") || !state_integer_in_range(d["mode"], 0.0, 0777.0)) return false;
        entry.mode = static_cast<unsigned>(d["mode"].num);
    } else if (entry.type == "symlink") {
        if (!d.has("link") || !d["link"].is_string()) return false;
        entry.link_target = d["link"].string;
        if (d.has("linkDirectory")) {
            if (!d["linkDirectory"].is_bool()) return false;
            entry.link_directory = d["linkDirectory"].boolean;
        }
    } else if (entry.type != "directory") {
        return false;
    }
    if (d.has("mtime")) {
        if (!d["mtime"].is_string()) return false;
        entry.local_mtime = d["mtime"].string;
    }
    return true;
}

bool load_task_state(const fs::path& root, const std::string& task_name, TaskState& state,
                     bool& found, std::string& error) {
    found = false;
    const fs::path path = state_path(root, task_name);
    json::Document d;
    if (!load_json_file(path, d, error)) {
        if (!filesystem::path_exists(path)) { error.clear(); return true; }
        return false;
    }
    if (!d.is_object() || !d.has("schema") ||
        !state_integer_in_range(d["schema"], kTaskStateSchemaVersion, kTaskStateSchemaVersion) ||
        !d.has("task") || !d["task"].is_string() || d["task"].string != task_name ||
        !d.has("key") || !d["key"].is_string()) {
        error = "invalid task state";
        return false;
    }
    state = TaskState{};
    state.schema = kTaskStateSchemaVersion;
    state.task = task_name;
    state.key = d["key"].string;
    if (d.has("platform") && d["platform"].is_string()) state.platform = d["platform"].string;
    if (d.has("cwd") && d["cwd"].is_string()) state.cwd = d["cwd"].string;
    if (d.has("commandSha") && d["commandSha"].is_string()) state.command_sha = d["commandSha"].string;
    if (d.has("scriptSha") && d["scriptSha"].is_string()) state.script_sha = d["scriptSha"].string;
    if (d.has("scriptContentSha") && d["scriptContentSha"].is_string()) state.script_content_sha = d["scriptContentSha"].string;
    if (d.has("argsSha") && d["argsSha"].is_string()) state.args_sha = d["argsSha"].string;
    if (d.has("configSha") && d["configSha"].is_string()) state.config_sha = d["configSha"].string;
    if (d.has("lastSuccess") && d["lastSuccess"].is_string()) state.last_success_unix = d["lastSuccess"].string;
    if (d.has("lastDurationMs") && d["lastDurationMs"].is_number())
        state.last_duration_ms = static_cast<long long>(d["lastDurationMs"].num);
    auto load_map = [&](const char* key, std::map<std::string, std::string>& target) {
        if (!d.has(key) || !d[key].is_object()) return;
        for (const auto& item : d[key].object)
            if (item.second.is_string()) target[item.first] = item.second.string;
    };
    load_map("envHashes", state.env_hashes);
    load_map("envInputHashes", state.env_input_hashes);
    load_map("toolchainHashes", state.toolchain_hashes);
    load_map("externalHashes", state.external_hashes);
    load_map("dependencies", state.dependencies);
    load_map("contentDependencies", state.content_dependencies);
    if (d.has("inputs") && d["inputs"].is_object()) {
        for (const auto& item : d["inputs"].object) {
            std::string normalized;
            if (!normalize_relative_pattern(item.first, normalized) || normalized != item.first) {
                error = "invalid task state input path";
                return false;
            }
            const auto& value = item.second;
            if (!value.is_object() || !value.has("type") || !value["type"].is_string()) {
                error = "invalid task state input entry";
                return false;
            }
            InputEntry entry;
            entry.type = value["type"].string;
            if (value.has("mode")) {
                if (!state_integer_in_range(value["mode"], 0.0, 0777.0)) {
                    error = "invalid task state input mode";
                    return false;
                }
                entry.mode = static_cast<unsigned>(value["mode"].num);
            }
            if (entry.type == "file") {
                const double max_u64 = static_cast<double>(std::numeric_limits<std::uint64_t>::max());
                if (!value.has("size") || !state_integer_in_range(value["size"], 0.0, max_u64) ||
                    !value.has("sha256") || !value["sha256"].is_string()) {
                    error = "invalid task state file input";
                    return false;
                }
                entry.size = static_cast<std::uint64_t>(value["size"].num);
                entry.sha256 = value["sha256"].string;
            } else if (entry.type == "directory") {
                entry.size = 0;
                entry.sha256.clear();
            } else if (entry.type == "symlink") {
                if (!value.has("link") || !value["link"].is_string()) {
                    error = "invalid task state symlink input";
                    return false;
                }
                entry.link_target = value["link"].string;
            } else {
                error = "invalid task state input type";
                return false;
            }
            state.inputs[item.first] = std::move(entry);
        }
    }
    if (d.has("outputs") && d["outputs"].is_array()) {
        for (const auto& item : d["outputs"].array) {
            OutputEntry entry;
            if (!output_entry_from_json(item, entry)) {
                error = "invalid task state output entry";
                return false;
            }
            state.outputs.push_back(std::move(entry));
        }
    }
    found = true;
    return true;
}

bool write_task_state(const fs::path& root, const TaskState& state, std::string& error) {
    json::Document d = json::Document::make_object();
    d["schema"] = kTaskStateSchemaVersion;
    d["task"] = state.task;
    d["key"] = state.key;
    d["platform"] = state.platform;
    d["cwd"] = state.cwd;
    d["commandSha"] = state.command_sha;
    d["scriptSha"] = state.script_sha;
    d["scriptContentSha"] = state.script_content_sha;
    d["argsSha"] = state.args_sha;
    d["configSha"] = state.config_sha;
    d["lastSuccess"] = state.last_success_unix;
    d["lastDurationMs"] = static_cast<double>(state.last_duration_ms);
    auto save_map = [&](const char* key, const std::map<std::string, std::string>& values) {
        json::Document obj = json::Document::make_object();
        for (const auto& item : values) obj[item.first] = item.second;
        d[key] = obj;
    };
    save_map("envHashes", state.env_hashes);
    save_map("envInputHashes", state.env_input_hashes);
    save_map("toolchainHashes", state.toolchain_hashes);
    save_map("externalHashes", state.external_hashes);
    save_map("dependencies", state.dependencies);
    save_map("contentDependencies", state.content_dependencies);
    json::Document inputs = json::Document::make_object();
    for (const auto& item : state.inputs) {
        json::Document value = json::Document::make_object();
        value["type"] = item.second.type;
        value["mode"] = static_cast<double>(item.second.mode);
        if (item.second.type == "file") {
            value["size"] = static_cast<double>(item.second.size);
            value["sha256"] = item.second.sha256;
        } else if (item.second.type == "symlink") {
            value["link"] = item.second.link_target;
        }
        inputs[item.first] = value;
    }
    d["inputs"] = inputs;
    json::Document outputs = json::Document::make_array();
    for (const auto& entry : state.outputs) outputs.push_back(output_entry_to_json(entry, true));
    d["outputs"] = outputs;
    if (!save_json_file(state_path(root, state.task), d)) {
        error = "cannot write task state for '" + state.task + "'";
        return false;
    }
    return true;
}

void remove_task_state(const fs::path& root, const std::string& task_name) {
    std::error_code ec;
    fs::remove(state_path(root, task_name), ec);
}

std::string output_digest(const std::vector<OutputEntry>& outputs) {
    DigestWriter digest("nift-task-output-v1");
    for (const auto& entry : outputs) {
        digest.field("path", entry.path);
        digest.field("type", entry.type);
        if (entry.type == "file") {
            digest.field_u64("size", entry.size);
            digest.field("sha256", entry.sha256);
        } else if (entry.type == "symlink") {
            digest.field("link", entry.link_target);
            digest.field("linkDirectory", entry.link_directory ? "1" : "0");
        }
    }
    return digest.hex();
}

std::string result_fingerprint_from_outputs(const std::string& key,
                                            const std::vector<OutputEntry>& outputs) {
    std::string value = "result:" + key + ":";
    if (outputs.empty()) value += "outputless";
    else value += output_digest(outputs);
    return value;
}

std::string content_fingerprint_from_outputs(const std::vector<OutputEntry>& outputs) {
    std::vector<const OutputEntry*> sorted;
    sorted.reserve(outputs.size());
    for (const auto& entry : outputs) sorted.push_back(&entry);
    std::sort(sorted.begin(), sorted.end(), [](const OutputEntry* a, const OutputEntry* b) {
        return a->path < b->path;
    });
    DigestWriter digest("nift-task-output-content-v2");
    if (sorted.empty()) digest.field("outputless", "1");
    for (const auto* entry : sorted) {
        digest.field("path", entry->path);
        digest.field("type", entry->type);
        digest.field_u64("mode", entry->mode & 0777);
        if (entry->type == "file") {
            digest.field_u64("size", entry->size);
            digest.field("sha256", entry->sha256);
        } else if (entry->type == "symlink") {
            digest.field("link", entry->link_target);
            digest.field("linkDirectory", entry->link_directory ? "1" : "0");
        }
    }
    return "content:" + digest.hex();
}

std::string read_log_capture(const fs::path& path, std::size_t limit, bool& truncated) {
    truncated = false;
    std::error_code ec;
    const auto size = fs::file_size(path, ec);
    if (ec || size == 0) return {};
    std::ifstream in(path, std::ios::binary);
    if (!in) return {};
    std::string result;
    result.resize(static_cast<std::size_t>(std::min<std::uintmax_t>(size, limit)));
    in.read(&result[0], static_cast<std::streamsize>(result.size()));
    result.resize(static_cast<std::size_t>(in.gcount()));
    truncated = size > limit;
    return result;
}

void stream_log_file(const fs::path& path, std::ostream& out) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return;
    char buffer[16384];
    while (in) {
        in.read(buffer, sizeof buffer);
        const auto got = in.gcount();
        if (got > 0) out.write(buffer, got);
    }
    out.flush();
}

void trim_log(std::string& text, std::size_t limit, bool& truncated) {
    if (text.size() <= limit) return;
    text.resize(limit);
    truncated = true;
}

} // namespace

struct GraphResult {
    bool ok = false;
    std::string error;
    std::vector<GraphNode> nodes;
    std::vector<int> topo_order;
    std::unordered_map<std::string, int> index;
};

static GraphResult build_graph(const Config& config, const std::vector<std::string>& roots,
                               const std::vector<std::string>& forwarded) {
    GraphResult result;
    for (const auto& root : roots) {
        if (!config.tasks.count(root)) {
            result.error = "unknown task '" + root + "'";
            return result;
        }
    }
    std::map<std::string, int> color;
    struct Frame { std::string name; std::size_t next = 0; };
    std::vector<Frame> stack;

    auto ensure_node = [&](const std::string& name, const std::string& parent, bool is_root) -> int {
        auto found = result.index.find(name);
        if (found != result.index.end()) return found->second;
        GraphNode node;
        node.name = name;
        node.definition = &config.tasks.at(name);
        node.parent = parent;
        node.is_root = is_root;
        for (const auto& dep : node.definition->depends_on)
            if (std::find(node.deps.begin(), node.deps.end(), dep) == node.deps.end())
                node.deps.push_back(dep);
        for (const auto& dep : node.definition->depends_on_content) {
            if (std::find(node.deps.begin(), node.deps.end(), dep) == node.deps.end())
                node.deps.push_back(dep);
            if (std::find(node.content_deps.begin(), node.content_deps.end(), dep) ==
                node.content_deps.end())
                node.content_deps.push_back(dep);
        }
        const int idx = static_cast<int>(result.nodes.size());
        result.nodes.push_back(std::move(node));
        result.index[name] = idx;
        return idx;
    };

    for (const auto& root_name : roots) {
        if (color[root_name] == 2) continue;
        const int root_idx = ensure_node(root_name, {}, true);
        if (roots.size() == 1 && !forwarded.empty())
            result.nodes[root_idx].forwarded = forwarded;
        if (color[root_name] == 1) {
            result.error = "dependency cycle detected: " + root_name + " -> " + root_name;
            return result;
        }
        color[root_name] = 1;
        stack.push_back(Frame{root_name, 0});
        while (!stack.empty()) {
            const std::string current_name = stack.back().name;
            const std::size_t next = stack.back().next;
            const int idx = result.index.at(current_name);
            if (next < result.nodes[static_cast<std::size_t>(idx)].deps.size()) {
                const std::string dep =
                    result.nodes[static_cast<std::size_t>(idx)].deps[next];
                stack.back().next = next + 1;
                if (!config.tasks.count(dep)) {
                    result.error = "task '" + current_name + "' depends on unknown task '" + dep + "'";
                    return result;
                }
                if (color[dep] == 1) {
                    std::string chain;
                    bool started = false;
                    for (const auto& item : stack) {
                        if (item.name == dep) started = true;
                        if (!started) continue;
                        if (!chain.empty()) chain += " -> ";
                        chain += item.name;
                    }
                    if (!chain.empty()) chain += " -> ";
                    chain += dep;
                    result.error = "dependency cycle detected: " + chain;
                    return result;
                }
                if (color[dep] == 2) continue;
                ensure_node(dep, current_name, false);
                color[dep] = 1;
                stack.push_back(Frame{dep, 0});
            } else {
                color[current_name] = 2;
                result.topo_order.push_back(idx);
                stack.pop_back();
            }
        }
    }
    for (auto& node : result.nodes) {
        for (const auto& dep : node.deps) {
            const int dep_idx = result.index.at(dep);
            auto& dependents = result.nodes[static_cast<std::size_t>(dep_idx)].dependents;
            if (std::find(dependents.begin(), dependents.end(), node.name) == dependents.end())
                dependents.push_back(node.name);
        }
    }
    result.ok = true;
    return result;
}

struct CacheRuntime {
    bool local_read = true;
    bool local_write = true;
    RemoteCacheSettings remote;
};

class Runner {
public:
    Runner(fs::path root, Config config, RunOptions options, std::string self_executable,
           std::string cache_root, bool shared_cache, std::string namespace_id,
           long long max_bytes, CacheRuntime runtime)
        : root_(std::move(root)), config_(std::move(config)), options_(std::move(options)),
          self_executable_(std::move(self_executable)),
          cache_(cache_root, shared_cache, namespace_id, max_bytes),
          cache_enabled_(!options_.no_cache), runtime_(std::move(runtime)) {
        if (runtime_.remote.configured &&
            (runtime_.remote.read_enabled || runtime_.remote.write_enabled)) {
            remote_.reset(new RemoteCacheClient(runtime_.remote,
                                                root_ / ".nift" / "tasks" / "remote-tmp"));
            remote_->set_cancel_check(
                [] { return build_cancel::active() && build_cancel::requested(); });
        }
    }

    const fs::path& root() const { return root_; }
    const Config& config() const { return config_; }
    const RunOptions& options() const { return options_; }
    TaskCache& cache() { return cache_; }
    bool local_read_enabled() const { return runtime_.local_read; }
    bool local_write_enabled() const { return runtime_.local_write; }
    const CacheRuntime& runtime_settings() const { return runtime_; }
    RemoteCacheClient::Stats remote_stats() const {
        return remote_ ? remote_->stats() : RemoteCacheClient::Stats{};
    }
    bool remote_active() const { return remote_ && remote_->enabled(); }
    std::string remote_namespace() const {
        return remote_ ? remote_->namespace_id() : std::string();
    }

    void diagnostic(const std::string& message) {
        if (options_.json) {
            std::lock_guard<std::mutex> guard(diagnostic_mutex_);
            diagnostics_.push_back(message);
        } else {
            std::cerr << console::dim("nift: " + message) << "\n";
        }
    }

    std::vector<std::string> diagnostics() {
        std::lock_guard<std::mutex> guard(diagnostic_mutex_);
        return diagnostics_;
    }

    void set_result_fingerprint(const std::string& task, const std::string& value) {
        std::lock_guard<std::mutex> guard(result_mutex_);
        result_fingerprints_[task] = value;
    }

    void set_content_fingerprint(const std::string& task, const std::string& value) {
        std::lock_guard<std::mutex> guard(result_mutex_);
        content_fingerprints_[task] = value;
    }

    void clear_input_caches() {
        std::lock_guard<std::mutex> guard(input_cache_mutex_);
        input_scan_cache_.clear();
        external_scan_cache_.clear();
        file_hash_cache_.clear();
    }

    bool compute_fingerprint(const GraphNode& node, const TaskState& previous,
                             bool has_previous, TaskReport& report, Fingerprint& fp,
                             std::string& error);
    EvalResult execute_node(const GraphNode& node, const GraphResult& graph,
                            long long queue_ms);

private:
    fs::path root_;
    Config config_;
    RunOptions options_;
    std::string self_executable_;
    TaskCache cache_;
    bool cache_enabled_;
    CacheRuntime runtime_;
    std::unique_ptr<RemoteCacheClient> remote_;
    std::mutex probe_mutex_;
    std::map<std::string, std::string> probe_cache_;
    std::set<std::string> probe_inflight_;
    std::condition_variable probe_cv_;
    std::map<std::string, bool> persistent_probe_success_;
    std::mutex result_mutex_;
    std::map<std::string, std::string> result_fingerprints_;
    std::map<std::string, std::string> content_fingerprints_;
    std::mutex input_cache_mutex_;
    std::map<std::string, std::map<std::string, InputEntry>> input_scan_cache_;
    std::map<std::string, std::map<std::string, InputEntry>> external_scan_cache_;
    SharedInputHashCache file_hash_cache_;
    std::mutex persistent_probe_mutex_;
    std::map<std::string, std::string> persistent_probe_memory_;
    std::mutex diagnostic_mutex_;
    std::vector<std::string> diagnostics_;

    struct ProbeOutcome {
        std::string digest;
        bool success = false;
    };

    ProbeOutcome run_probe_impl(const std::string& command, const fs::path& context_cwd,
                                const std::string& identity_extra) {
        const std::string cache_key = command + "\x1f" + context_cwd.generic_string() +
                                      "\x1f" + identity_extra;
        {
            std::unique_lock<std::mutex> guard(probe_mutex_);
            for (;;) {
                const auto found = probe_cache_.find(cache_key);
                if (found != probe_cache_.end()) {
                    const auto cached = persistent_probe_success_.find(found->second);
                    return ProbeOutcome{found->second,
                        cached == persistent_probe_success_.end() ? true : cached->second};
                }
                if (!probe_inflight_.count(cache_key)) {
                    probe_inflight_.insert(cache_key);
                    break;
                }
                probe_cv_.wait(guard);
            }
        }
        ProcessSpec spec;
#ifdef _WIN32
        spec.program = "cmd.exe";
        spec.raw_command_line = "cmd.exe /D /S /C \"" + command + "\"";
#else
        spec.program = "/bin/sh";
        spec.args = {"-c", command};
#endif
        spec.cwd = context_cwd;
        const fs::path probe_dir = root_ / ".nift" / "tasks" / "tmp";
        std::error_code dir_ec;
        fs::create_directories(probe_dir, dir_ec);
        fs::path out_path, err_path;
        ProcessResult result;
        if (!dir_ec) {
            const unsigned long long pid =
#ifdef _WIN32
                static_cast<unsigned long long>(GetCurrentProcessId());
#else
                static_cast<unsigned long long>(getpid());
#endif
            const auto id = runner_temp_counter.fetch_add(1, std::memory_order_relaxed);
            out_path = probe_dir / ("probe-out-" + std::to_string(pid) + "-" + std::to_string(id));
            err_path = probe_dir / ("probe-err-" + std::to_string(pid) + "-" + std::to_string(id));
            spec.stdout_path = out_path.string();
            spec.stderr_path = err_path.string();
            result = nift_run_process(spec, false, false);
        } else {
            result = nift_run_process(spec, true, false);
        }
        DigestWriter digest("nift-toolchain-probe-v1");
        digest.field("command", command);
        if (!identity_extra.empty()) digest.field("identity", identity_extra);
        digest.field("launched", result.launched ? "1" : "0");
        digest.field("exit", std::to_string(result.exit_code));
        digest.field("error", result.error);
        digest.field("captureLimitExceeded", result.capture_limit_exceeded);
        auto digest_capture = [&](const char* label, const fs::path& path, const std::string& captured) {
            if (!path.empty()) {
                const auto hashed = nift::crypto::sha256_file(path);
                if (hashed.ok()) {
                    digest.field(std::string(label) + "Size", std::to_string(hashed.size));
                    digest.field(std::string(label) + "Sha", nift::crypto::sha256_hex(hashed.digest));
                } else {
                    digest.field(std::string(label) + "Status", std::to_string(static_cast<int>(hashed.status)));
                }
                std::error_code remove_ec;
                fs::remove(path, remove_ec);
            } else {
                digest.field(std::string(label) + "Size", std::to_string(captured.size()));
                digest.field(std::string(label) + "Sha", sha256_text(captured));
            }
        };
        digest_capture("stdout", out_path, result.out);
        digest_capture("stderr", err_path, result.err);
        const std::string value = digest.hex();
        const bool success = result.launched && result.exit_code == 0;
        {
            std::lock_guard<std::mutex> guard(probe_mutex_);
            probe_cache_[cache_key] = value;
            persistent_probe_success_[value] = success;
            probe_inflight_.erase(cache_key);
        }
        probe_cv_.notify_all();
        return ProbeOutcome{value, success};
    }

    std::string run_toolchain_probe(const std::string& command) {
        return run_probe_impl(command, root_, {}).digest;
    }

    static void append_key_reasons(const TaskState& previous, bool has_previous,
                                   const Fingerprint& current, std::vector<Reason>& reasons) {
        if (!has_previous) {
            reasons.push_back(Reason{"first-run", {}, {}, {}});
            return;
        }
        if (previous.key == current.key) return;
        if (previous.platform != current.platform)
            reasons.push_back(Reason{"platform-changed", {}, {}, {}});
        if (previous.config_sha != current.config_sha)
            reasons.push_back(Reason{"task-config-changed", {}, {}, {}});
        if (previous.args_sha != current.args_sha)
            reasons.push_back(Reason{"arguments-changed", {}, {}, {}});
        for (const auto& item : current.inputs) {
            const auto old = previous.inputs.find(item.first);
            if (old == previous.inputs.end()) {
                reasons.push_back(Reason{"input-added", item.first, {}, {}});
            } else if (old->second.type != item.second.type ||
                       old->second.size != item.second.size ||
                       old->second.mode != item.second.mode ||
                       old->second.sha256 != item.second.sha256 ||
                       old->second.link_target != item.second.link_target) {
                reasons.push_back(Reason{"input-changed", item.first, {}, {}});
            }
        }
        for (const auto& item : previous.inputs) {
            if (!current.inputs.count(item.first))
                reasons.push_back(Reason{"input-removed", item.first, {}, {}});
        }
        for (const auto& item : current.env_hashes) {
            const auto old = previous.env_hashes.find(item.first);
            if (old == previous.env_hashes.end() || old->second != item.second)
                reasons.push_back(Reason{"environment-changed", {}, item.first, {}});
        }
        for (const auto& item : previous.env_hashes) {
            if (!current.env_hashes.count(item.first))
                reasons.push_back(Reason{"environment-changed", {}, item.first, {}});
        }
        for (const auto& item : current.env_input_hashes) {
            const auto old = previous.env_input_hashes.find(item.first);
            if (old == previous.env_input_hashes.end() || old->second != item.second)
                reasons.push_back(Reason{"environment-changed", {}, item.first, {}});
        }
        for (const auto& item : previous.env_input_hashes) {
            if (!current.env_input_hashes.count(item.first))
                reasons.push_back(Reason{"environment-changed", {}, item.first, {}});
        }
        for (const auto& item : current.toolchain_hashes) {
            const auto old = previous.toolchain_hashes.find(item.first);
            if (old == previous.toolchain_hashes.end() || old->second != item.second)
                reasons.push_back(Reason{"toolchain-changed", {}, item.first, {}});
        }
        for (const auto& item : previous.toolchain_hashes) {
            if (!current.toolchain_hashes.count(item.first))
                reasons.push_back(Reason{"toolchain-changed", {}, item.first, {}});
        }
        for (const auto& item : current.dependencies) {
            const auto old = previous.dependencies.find(item.first);
            if (old == previous.dependencies.end() || old->second != item.second)
                reasons.push_back(Reason{"dependency-changed", {}, item.first, {}});
        }
        for (const auto& item : previous.dependencies) {
            if (!current.dependencies.count(item.first))
                reasons.push_back(Reason{"dependency-changed", {}, item.first, {}});
        }
        for (const auto& item : current.content_dependencies) {
            const auto old = previous.content_dependencies.find(item.first);
            if (old == previous.content_dependencies.end() || old->second != item.second)
                reasons.push_back(Reason{"content-dependency-changed", {}, item.first, {}});
        }
        for (const auto& item : previous.content_dependencies) {
            if (!current.content_dependencies.count(item.first))
                reasons.push_back(Reason{"content-dependency-changed", {}, item.first, {}});
        }
        for (const auto& item : current.external_hashes) {
            const auto old = previous.external_hashes.find(item.first);
            if (old == previous.external_hashes.end() || old->second != item.second)
                reasons.push_back(Reason{"external-input-changed", {}, item.first, {}});
        }
        for (const auto& item : previous.external_hashes) {
            if (!current.external_hashes.count(item.first))
                reasons.push_back(Reason{"external-input-changed", {}, item.first, {}});
        }
        if (reasons.empty())
            reasons.push_back(Reason{"task-config-changed", {}, {}, {}});
    }
};

bool Runner::compute_fingerprint(const GraphNode& node, const TaskState& previous,
                                 bool has_previous, TaskReport& report, Fingerprint& fp,
                                 std::string& error) {
    const Clock::time_point hash_start = Clock::now();
    const TaskDefinition& task = *node.definition;
    fp = Fingerprint{};
    fp.platform = host_platform_signature();
    fp.cwd = task.cwd;
    error.clear();

    std::vector<std::string> effective_args = task.args;
    effective_args.insert(effective_args.end(), node.forwarded.begin(), node.forwarded.end());
    {
        DigestWriter d("nift-task-args-v1");
        for (const auto& arg : effective_args) d.update_field(arg);
        fp.args_sha = d.hex();
    }

    if (task.is_script()) {
        fp.script_sha = sha256_text("script:" + task.script);
        const auto content = filesystem::read_file_checked(root_ / task.script);
        if (!content) {
            error = "script does not exist or is not readable: " + task.script;
            return false;
        }
        fp.script_content_sha = sha256_text(*content);
    } else {
        fp.command_sha = sha256_text("command:" + task.command);
    }

    for (const auto& entry : task.env)
        fp.env_hashes[entry.first] = sha256_text(entry.first + "=" + entry.second);
    for (const auto& name : task.env_inputs) {
        std::string value;
        bool set = false;
        const auto declared = task.env.find(name);
        if (declared != task.env.end()) {
            value = declared->second;
            set = true;
        } else if (const char* env = std::getenv(name.c_str())) {
            value = env;
            set = true;
        }
        std::string framed;
        if (set) {
            framed = "set";
            framed.push_back('\0');
            framed += name;
            framed.push_back('\0');
            framed += value;
        } else {
            framed = "unset";
            framed.push_back('\0');
            framed += name;
        }
        fp.env_input_hashes[name] = sha256_text(framed);
    }

    const Clock::time_point toolchain_start = Clock::now();
    for (const auto& probe : task.toolchain) {
        if (options_.dry_run)
            fp.toolchain_hashes[probe] = sha256_text("probe-not-executed:" + probe);
        else
            fp.toolchain_hashes[probe] = run_toolchain_probe(probe);
    }
    for (const auto& ref : task.toolchain_refs) {
        const auto found = config_.toolchains.find(ref);
        if (found == config_.toolchains.end()) {
            error = "unknown toolchain '" + ref + "'";
            return false;
        }
        const ToolchainDefinition& def = found->second;
        if (def.persistent && def.inputs.empty() && def.env_inputs.empty() &&
            def.external_inputs.empty()) {
            error = "persistent toolchain '" + ref + "' must declare inputs, envInputs or externalInputs";
            return false;
        }
        DigestWriter deps("nift-toolchain-ref-deps-v1");
        deps.field("name", ref);
        deps.field("command", def.command);
        deps.field("cwd", def.cwd);
        std::vector<std::string> env_names = def.env_inputs;
        std::sort(env_names.begin(), env_names.end());
        for (const auto& name : env_names) {
            std::string value;
            bool set = false;
            const auto declared = task.env.find(name);
            if (declared != task.env.end()) { value = declared->second; set = true; }
            else if (const char* env = std::getenv(name.c_str())) { value = env; set = true; }
            deps.field("envName", name);
            if (set) { deps.field("envState", "set"); deps.field("envValue", value); }
            else deps.field("envState", "unset");
        }
        TaskDefinition input_task;
        input_task.inputs = def.inputs;
        std::map<std::string, InputEntry> ref_inputs;
        {
            const std::string cache_key = "toolchain:" + ref;
            std::lock_guard<std::mutex> guard(input_cache_mutex_);
            const auto cached = input_scan_cache_.find(cache_key);
            if (cached != input_scan_cache_.end()) ref_inputs = cached->second;
        }
        if (ref_inputs.empty() && !def.inputs.empty()) {
            std::string input_error;
            if (!collect_inputs(root_, input_task, ref_inputs, input_error,
                                cache_.root(), &file_hash_cache_)) {
                error = "cannot fingerprint toolchain '" + ref + "': " + input_error;
                return false;
            }
            std::lock_guard<std::mutex> guard(input_cache_mutex_);
            input_scan_cache_["toolchain:" + ref] = ref_inputs;
        }
        for (const auto& item : ref_inputs) {
            deps.field("inputPath", item.first);
            deps.field("inputType", item.second.type);
            deps.field_u64("inputMode", item.second.mode);
            if (item.second.type == "file") {
                deps.field_u64("inputSize", item.second.size);
                deps.field("inputSha", item.second.sha256);
            } else if (item.second.type == "symlink") {
                deps.field("inputLink", item.second.link_target);
                deps.field("inputSha", item.second.sha256);
            }
        }
        for (const auto& ext_ref : def.external_inputs) {
            const auto ext_found = config_.external_inputs.find(ext_ref);
            if (ext_found == config_.external_inputs.end()) {
                error = "toolchain '" + ref + "' references unknown external input '" + ext_ref + "'";
                return false;
            }
            const ExternalInputDefinition& ext_def = ext_found->second;
            std::string resolved = ext_def.path;
            for (;;) {
                const std::size_t begin = resolved.find("${");
                if (begin == std::string::npos) break;
                const std::size_t close = resolved.find('}', begin + 2);
                if (close == std::string::npos) {
                    error = "external input '" + ext_ref + "' has an unterminated environment reference";
                    return false;
                }
                const std::string name = resolved.substr(begin + 2, close - begin - 2);
                const char* value = std::getenv(name.c_str());
                if (value == nullptr) {
                    error = "external input '" + ext_ref + "' references unset environment variable '" + name + "'";
                    return false;
                }
                resolved.replace(begin, close - begin + 1, value);
            }
            fs::path ext_root(resolved);
            if (ext_root.is_relative()) ext_root = root_ / ext_root;
            ext_root = ext_root.lexically_normal();
            std::error_code ext_ec;
            deps.field("externalName", ext_ref);
            if (!ext_def.portable) deps.field("externalPath", ext_root.generic_string());
            for (const auto& name : ext_def.env_inputs) {
                std::string value;
                bool set = false;
                const auto declared = task.env.find(name);
                if (declared != task.env.end()) { value = declared->second; set = true; }
                else if (const char* env = std::getenv(name.c_str())) { value = env; set = true; }
                deps.field("externalEnvName", name);
                if (set) { deps.field("externalEnvValue", value); }
                else deps.field("externalEnvState", "unset");
            }
            if (!fs::exists(ext_root, ext_ec)) {
                if (!ext_def.allow_missing) {
                    error = "external input '" + ext_ref + "' path does not exist";
                    return false;
                }
                deps.field("externalMissing", "1");
            } else {
                TaskDefinition ext_task;
                if (ext_def.inputs.empty()) ext_task.inputs.push_back("**");
                else ext_task.inputs = ext_def.inputs;
                std::map<std::string, InputEntry> ext_entries;
                std::string ext_error;
                const fs::path base = fs::is_directory(ext_root, ext_ec) ? ext_root : ext_root.parent_path();
                if (base != ext_root) {
                    TaskDefinition single;
                    single.inputs = {ext_root.filename().generic_string()};
                    if (!collect_inputs(base, single, ext_entries, ext_error, {}, &file_hash_cache_)) {
                        error = "cannot fingerprint toolchain external input '" + ext_ref + "': " + ext_error;
                        return false;
                    }
                } else if (!collect_inputs(ext_root, ext_task, ext_entries, ext_error, {},
                                           &file_hash_cache_)) {
                    error = "cannot fingerprint toolchain external input '" + ext_ref + "': " + ext_error;
                    return false;
                }
                for (const auto& item : ext_entries) {
                    deps.field("externalPath", item.first);
                    deps.field("externalType", item.second.type);
                    deps.field_u64("externalMode", item.second.mode);
                    if (item.second.type == "file") {
                        deps.field_u64("externalSize", item.second.size);
                        deps.field("externalSha", item.second.sha256);
                    } else if (item.second.type == "symlink") {
                        deps.field("externalLink", item.second.link_target);
                        deps.field("externalSha", item.second.sha256);
                    }
                }
            }
        }
        const std::string dep_digest = deps.hex();
        const std::string probe_key = "ref:" + ref;
        if (options_.dry_run) {
            fp.toolchain_hashes[probe_key] = sha256_text("probe-not-executed:" + ref + ":" + dep_digest);
            continue;
        }
        if (def.persistent) {
            const fs::path probe_cache_path =
                root_ / ".nift" / "tasks" / "probes" / (dep_digest + ".json");
            json::Document stored;
            std::string stored_error;
            if (load_json_file(probe_cache_path, stored, stored_error) &&
                stored.is_object() && stored.has("schema") && stored["schema"].is_number() &&
                static_cast<int>(stored["schema"].num) == 1 &&
                stored.has("success") && stored["success"].is_bool() &&
                stored["success"].boolean &&
                stored.has("dependencies") && stored["dependencies"].is_string() &&
                stored["dependencies"].string == dep_digest &&
                stored.has("probe") && stored["probe"].is_string() &&
                stored["probe"].string.size() == 64) {
                fp.toolchain_hashes[probe_key] = stored["probe"].string;
                continue;
            }
        }
        const fs::path probe_cwd = def.cwd.empty() ? root_ : (root_ / def.cwd);
        if (!filesystem::path_exists(probe_cwd) || !fs::is_directory(probe_cwd)) {
            error = "toolchain '" + ref + "' working directory does not exist";
            return false;
        }
        const ProbeOutcome outcome = run_probe_impl(def.command, probe_cwd, dep_digest);
        if (!outcome.success) {
            error = "toolchain probe '" + ref + "' failed";
            return false;
        }
        fp.toolchain_hashes[probe_key] = outcome.digest;
        if (def.persistent) {
            const fs::path probe_cache_path =
                root_ / ".nift" / "tasks" / "probes" / (dep_digest + ".json");
            json::Document stored = json::Document::make_object();
            stored["schema"] = 1;
            stored["success"] = true;
            stored["dependencies"] = dep_digest;
            stored["probe"] = outcome.digest;
            std::error_code dir_ec;
            fs::create_directories(probe_cache_path.parent_path(), dir_ec);
            if (!dir_ec) save_json_file(probe_cache_path, stored);
        }
    }

    report.toolchain_ms += elapsed_ms(toolchain_start);
    const Clock::time_point input_start = Clock::now();
    {
        const std::string cache_key = "task:" + [&]() {
            std::string key;
            for (const auto& pattern : task.inputs) { key += pattern; key.push_back('\x1f'); }
            return key;
        }();
        bool cache_hit = false;
        {
            std::lock_guard<std::mutex> guard(input_cache_mutex_);
            const auto found = input_scan_cache_.find(cache_key);
            if (found != input_scan_cache_.end()) {
                fp.inputs = found->second;
                cache_hit = true;
            }
        }
        if (!cache_hit) {
            std::map<std::string, InputEntry> scanned;
            if (!collect_inputs(root_, task, scanned, error, cache_.root(),
                                &file_hash_cache_))
                return false;
            {
                std::lock_guard<std::mutex> guard(input_cache_mutex_);
                input_scan_cache_[cache_key] = scanned;
            }
            fp.inputs = std::move(scanned);
        }
    }
    for (const auto& item : fp.inputs)
        if (item.second.type == "file") fp.hashed_bytes += item.second.size;

    for (const auto& ref : task.external_inputs) {
        const auto found = config_.external_inputs.find(ref);
        if (found == config_.external_inputs.end()) {
            error = "unknown external input '" + ref + "'";
            return false;
        }
        const ExternalInputDefinition& def = found->second;
        std::string resolved = def.path;
        for (;;) {
            const std::size_t begin = resolved.find("${");
            if (begin == std::string::npos) break;
            const std::size_t close = resolved.find('}', begin + 2);
            if (close == std::string::npos) {
                error = "external input '" + ref + "' has an unterminated environment reference";
                return false;
            }
            const std::string name = resolved.substr(begin + 2, close - begin - 2);
            const char* value = std::getenv(name.c_str());
            if (value == nullptr) {
                error = "external input '" + ref + "' references unset environment variable '" + name + "'";
                return false;
            }
            resolved.replace(begin, close - begin + 1, value);
        }
        fs::path external_root(resolved);
        if (external_root.is_relative()) external_root = root_ / external_root;
        external_root = external_root.lexically_normal();
        std::error_code ec;
        if (!fs::exists(external_root, ec)) {
            if (def.allow_missing) {
                fp.external_hashes[ref] = sha256_text("external-missing:" + ref);
                continue;
            }
            error = "external input '" + ref + "' path does not exist";
            return false;
        }
        const std::string scan_key = "external:" + ref + "\x1f" +
            external_root.generic_string() + "\x1f" + [&]() {
                std::string key;
                for (const auto& pattern : def.inputs) { key += pattern; key.push_back('\x1f'); }
                return key;
            }();
        std::map<std::string, InputEntry> entries;
        bool cache_hit = false;
        {
            std::lock_guard<std::mutex> guard(input_cache_mutex_);
            const auto cached = external_scan_cache_.find(scan_key);
            if (cached != external_scan_cache_.end()) {
                entries = cached->second;
                cache_hit = true;
            }
        }
        if (!cache_hit) {
            TaskDefinition scan_task;
            if (def.inputs.empty()) scan_task.inputs.push_back("**");
            else scan_task.inputs = def.inputs;
            std::string input_error;
            if (fs::is_directory(external_root, ec)) {
                if (!collect_inputs(external_root, scan_task, entries, input_error, {},
                                    &file_hash_cache_)) {
                    error = "cannot fingerprint external input '" + ref + "': " + input_error;
                    return false;
                }
            } else {
                TaskDefinition file_task;
                const std::string name = external_root.filename().generic_string();
                file_task.inputs = {name};
                if (!collect_inputs(external_root.parent_path(), file_task, entries, input_error,
                                    {}, &file_hash_cache_)) {
                    error = "cannot fingerprint external input '" + ref + "': " + input_error;
                    return false;
                }
            }
            std::lock_guard<std::mutex> guard(input_cache_mutex_);
            external_scan_cache_[scan_key] = entries;
        }
        DigestWriter ext("nift-external-input-v1");
        ext.field("name", ref);
        if (!def.portable) ext.field("path", external_root.generic_string());
        {
            std::vector<std::string> env_names = def.env_inputs;
            std::sort(env_names.begin(), env_names.end());
            for (const auto& name : env_names) {
                std::string value;
                bool set = false;
                const auto declared = task.env.find(name);
                if (declared != task.env.end()) { value = declared->second; set = true; }
                else if (const char* env = std::getenv(name.c_str())) { value = env; set = true; }
                ext.field("envName", name);
                if (set) { ext.field("envState", "set"); ext.field("envValue", value); }
                else ext.field("envState", "unset");
            }
        }
        if (entries.empty()) ext.field("empty", "1");
        for (const auto& item : entries) {
            ext.field("path", item.first);
            ext.field("type", item.second.type);
            ext.field_u64("mode", item.second.mode);
            if (item.second.type == "file") {
                ext.field_u64("size", item.second.size);
                ext.field("sha256", item.second.sha256);
            } else if (item.second.type == "symlink") {
                ext.field("link", item.second.link_target);
                ext.field("sha256", item.second.sha256);
            }
        }
        fp.external_hashes[ref] = ext.hex();
    }

    report.input_ms += elapsed_ms(input_start);
    {
        DigestWriter config("nift-task-config-v1");
        config.field("task", task.name);
        config.field("command", task.command);
        config.field("script", task.script);
        config.field("scriptContent", fp.script_content_sha);
        if (task.is_script()) config.field("scriptRuntime", "nift-script-runtime-v1");
        config.field("cwd", task.cwd);
        config.field("cache", task.cache ? "1" : "0");
        config.field("portable", task.portable ? "1" : "0");
        for (const auto& pattern : task.inputs) config.field("inputPattern", pattern);
        for (const auto& pattern : task.outputs) config.field("outputPattern", pattern);
        if (!task.depends_on_content.empty()) {
            for (const auto& dependency : task.depends_on_content)
                config.field("contentDependency", dependency);
        }
        if (!task.toolchain_refs.empty()) {
            for (const auto& ref : task.toolchain_refs)
                config.field("toolchainRef", ref);
        }
        if (!task.external_inputs.empty()) {
            for (const auto& ref : task.external_inputs)
                config.field("externalInput", ref);
        }
        fp.config_sha = config.hex();
    }

    {
        std::lock_guard<std::mutex> guard(result_mutex_);
        for (const auto& dependency : task.depends_on) {
            const auto found = result_fingerprints_.find(dependency);
            fp.dependencies[dependency] = found == result_fingerprints_.end()
                ? "missing" : found->second;
        }
        for (const auto& dependency : task.depends_on_content) {
            const auto found = content_fingerprints_.find(dependency);
            fp.content_dependencies[dependency] = found == content_fingerprints_.end()
                ? "missing" : found->second;
        }
    }

    DigestWriter key_digest(kTaskKeyDomain);
    key_digest.field("task", task.name);
    key_digest.field("platform", fp.platform);
    if (!task.portable) {
        key_digest.field("portable", "0");
        key_digest.field("root", root_.lexically_normal().generic_string());
    } else {
        key_digest.field("portable", "1");
    }
    key_digest.field("configSha", fp.config_sha);
    key_digest.field("commandSha", fp.command_sha);
    key_digest.field("scriptSha", fp.script_sha);
    key_digest.field("scriptContentSha", fp.script_content_sha);
    key_digest.field("argsSha", fp.args_sha);
    for (const auto& item : fp.env_hashes) key_digest.field("env:" + item.first, item.second);
    for (const auto& item : fp.env_input_hashes) key_digest.field("envInput:" + item.first, item.second);
    for (const auto& item : fp.toolchain_hashes) key_digest.field("toolchain:" + item.first, item.second);
    for (const auto& item : fp.external_hashes) key_digest.field("ext:" + item.first, item.second);
    for (const auto& item : fp.dependencies) key_digest.field("dep:" + item.first, item.second);
    for (const auto& item : fp.content_dependencies)
        key_digest.field("depContent:" + item.first, item.second);
    for (const auto& item : fp.inputs) {
        key_digest.field("inputPath", item.first);
        key_digest.field("inputType", item.second.type);
        key_digest.field_u64("inputMode", item.second.mode);
        if (item.second.type == "file") {
            key_digest.field_u64("inputSize", item.second.size);
            key_digest.field("inputSha", item.second.sha256);
        } else if (item.second.type == "directory") {
            key_digest.field("inputDirectory", "1");
        } else {
            key_digest.field("inputLink", item.second.link_target);
            key_digest.field("inputSha", item.second.sha256);
        }
    }
    fp.key = key_digest.hex();
    report.cache_key = fp.key;
    report.hashing_ms += elapsed_ms(hash_start);
    report.bytes_read += static_cast<long long>(fp.hashed_bytes);

    append_key_reasons(previous, has_previous, fp, report.reasons);
    if (has_previous && previous.key == fp.key) {
        std::string reason_path, reason_type;
        if (!outputs_match_state(root_, previous.outputs, reason_path, reason_type))
            report.reasons.push_back(Reason{reason_type, reason_path, {}, {}});
    }
    return true;
}

EvalResult Runner::execute_node(const GraphNode& node, const GraphResult& graph,
                                long long queue_ms) {
    const TaskDefinition& task = *node.definition;
    auto build_chain = [&]() {
        std::vector<std::string> reversed;
        std::set<std::string> seen;
        std::string cursor = node.name;
        while (!cursor.empty() && seen.insert(cursor).second) {
            reversed.push_back(cursor);
            const auto found = graph.index.find(cursor);
            if (found == graph.index.end()) break;
            cursor = graph.nodes[static_cast<std::size_t>(found->second)].parent;
        }
        std::reverse(reversed.begin(), reversed.end());
        return reversed;
    };
    const Clock::time_point node_start = Clock::now();
    EvalResult out;
    out.report.task = node.name;
    out.report.cacheable = task.cache;
    out.report.queue_ms = queue_ms;
    out.report.dependencies = node.deps;
    out.report.status = "failed";
    out.report.exit_code = 1;

    auto elapsed = [&]() { return elapsed_ms(node_start); };
    auto finish_failure = [&](const std::string& message, int code, const std::string& status) {
        out.report.status = status;
        out.report.success = false;
        out.report.exit_code = code > 0 ? code : 1;
        out.report.error = message;
        out.report.duration_ms = elapsed();
        out.success = false;
        return out;
    };
    auto is_cancelled = [] { return build_cancel::active() && build_cancel::requested(); };
    if (is_cancelled())
        return finish_failure("task cancelled", build_cancel::exit_code(), "cancelled");

    const auto outer_stack = task_stack();
    const std::string identity = task_identity(root_, node.name);
    bool recursive = false;
    std::string display_chain;
    for (const auto& entry : outer_stack) {
        if (!display_chain.empty()) display_chain += " -> ";
        display_chain += task_display_name(entry);
        if (entry == identity) recursive = true;
    }
    if (recursive) {
        for (const auto& name : build_chain()) {
            if (!display_chain.empty()) display_chain += " -> ";
            display_chain += name;
        }
        out.report.reasons.push_back(Reason{"recursive", {}, node.name, {}});
        return finish_failure("recursive task invocation: " + display_chain, 1, "failed");
    }

    TaskState previous_state;
    bool has_previous = false;
    std::string state_error;
    if (!load_task_state(root_, node.name, previous_state, has_previous, state_error)) {
        diagnostic("ignoring invalid task state for '" + node.name + "': " + state_error);
        has_previous = false;
    }

    Fingerprint fp;
    std::string fingerprint_error;
    if (!compute_fingerprint(node, previous_state, has_previous, out.report, fp, fingerprint_error))
        return finish_failure(fingerprint_error, 1, "failed");
    if (is_cancelled())
        return finish_failure("task cancelled", build_cancel::exit_code(), "cancelled");

    const bool incremental_eligible = task.cache || !task.outputs.empty() || !task.inputs.empty();
    bool state_outputs_valid = false;
    if (has_previous && previous_state.key == fp.key) {
        std::string reason_path, reason_type;
        state_outputs_valid = outputs_match_state(root_, previous_state.outputs,
                                                  reason_path, reason_type);
        if (!state_outputs_valid) {
            bool already = false;
            for (const auto& reason : out.report.reasons)
                if (reason.type == reason_type && reason.path == reason_path) already = true;
            if (!already) out.report.reasons.push_back(Reason{reason_type, reason_path, {}, {}});
        }
    }
    const bool can_skip = !options_.force && incremental_eligible &&
                          has_previous && previous_state.key == fp.key && state_outputs_valid;
    if (can_skip) {
        out.report.status = "up-to-date";
        out.report.action = "skip";
        out.report.source = "incremental-state";
        out.report.original_duration_ms = previous_state.last_duration_ms;
        out.report.estimated_saved_ms = previous_state.last_duration_ms;
        out.report.duration_ms = elapsed();
        out.report.success = true;
        out.report.exit_code = 0;
        out.success = true;
        out.result_fingerprint = result_fingerprint_from_outputs(fp.key, previous_state.outputs);
        out.content_fingerprint = content_fingerprint_from_outputs(previous_state.outputs);
        return out;
    }

    auto validate_loaded_manifest = [&](const CacheManifest& manifest, std::string& error) -> bool {
        error.clear();
        const std::string expected_command = fp.command_sha.empty() ? fp.script_sha : fp.command_sha;
        if (manifest.platform != fp.platform) {
            error = "cache manifest platform mismatch";
        } else if (manifest.task != node.name) {
            error = "cache manifest task mismatch";
        } else if (manifest.config_sha != fp.config_sha) {
            error = "cache manifest configuration mismatch";
        } else if (expected_command.empty() || manifest.command_sha != expected_command) {
            error = "cache manifest command mismatch";
        } else if (!validate_manifest_outputs(task, manifest, error)) {
            // validation_error set
        }
        return error.empty();
    };

    auto load_manifest_checked = [&](CacheManifest& manifest, std::string& error) -> bool {
        bool valid = cache_.load_manifest(fp.key, manifest, error);
        if (valid) {
            std::string validation_error;
            if (!validate_loaded_manifest(manifest, validation_error)) {
                error = validation_error;
                valid = false;
            }
        }
        return valid;
    };

    const bool cache_lookup = task.cache && cache_enabled_ && !options_.force && runtime_.local_read;
    if (options_.dry_run) {
        std::string action = "execute";
        std::string status = "cache-miss";
        std::string source = "prediction";
        long long original = 0;
        std::vector<OutputEntry> result_outputs;
        if (cache_lookup) {
            CacheManifest manifest;
            std::string load_error;
            if (load_manifest_checked(manifest, load_error)) {
                action = "restore";
                status = "would-restore";
                source = cache_.source_name();
                original = manifest.original_duration_ms;
                result_outputs = manifest.outputs;
            } else if (!load_error.empty() && load_error != "file does not exist") {
                out.report.reasons.push_back(Reason{"cache-corrupt", {}, {}, load_error});
            }
        }
        out.report.status = status;
        out.report.action = action;
        out.report.source = source;
        out.report.original_duration_ms = original;
        out.report.estimated_saved_ms = original;
        out.report.duration_ms = elapsed();
        out.report.success = true;
        out.report.exit_code = 0;
        out.success = true;
        out.result_fingerprint = result_fingerprint_from_outputs(fp.key, result_outputs) +
                                 (action == "execute" ? ":predicted-execute" : "");
        out.content_fingerprint = content_fingerprint_from_outputs(result_outputs) +
                                  (action == "execute" ? ":predicted-execute" : "");
        return out;
    }

    FileLock key_lock;
    bool key_held = false;
    bool use_cache = task.cache && cache_enabled_;
    auto cancelled_cb = [] { return build_cancel::active() && build_cancel::requested(); };
    auto mark_failed = [&](const std::string& message, int code, const std::string& status) {
        if (use_cache && key_held && runtime_.local_write) {
            TaskCache::FailureRecord failure;
            failure.status = status;
            failure.exit_code = code > 0 ? code : 1;
            failure.message = message;
            failure.finished_unix_ns = unix_nanoseconds();
            std::string failure_error;
            cache_.write_failure(fp.key, failure, failure_error);
        }
        remove_task_state(root_, node.name);
        return finish_failure(message, code, status);
    };

    auto restore_manifest = [&](const CacheManifest& manifest, bool release_key,
                                bool& restored, TaskCache& restore_cache,
                                const std::string& restore_source,
                                bool allow_local_touch) -> bool {
        restored = false;
        const Clock::time_point restore_start = Clock::now();
        std::string restore_error;
        std::uint64_t artifacts = 0, bytes_read = 0, bytes_written = 0;
        FileLock maintenance;
        std::string maintenance_error;
        const bool needs_maintenance = &restore_cache == &cache_;
        if (needs_maintenance &&
            !maintenance.try_lock(cache_.maintenance_lock_path(), LockMode::Shared,
                                  maintenance_error) &&
            !maintenance.lock(cache_.maintenance_lock_path(), LockMode::Shared,
                              cancelled_cb, maintenance_error)) {
            out.report.restore_ms = elapsed_ms(restore_start);
            if (!is_cancelled())
                out.report.reasons.push_back(Reason{"cache-corrupt", {}, {}, maintenance_error});
            return false;
        }
        if (is_cancelled()) { maintenance.unlock(); return false; }
        if (release_key && key_lock.held()) key_lock.unlock();
        clear_input_caches();
        const bool ok = restore_outputs(root_, task, manifest, restore_cache,
                                        has_previous ? previous_state.outputs
                                                     : std::vector<OutputEntry>{},
                                        artifacts, bytes_read, bytes_written, restore_error,
                                        cancelled_cb,
                                        config_.task_restore_workers);
        maintenance.unlock();
        out.report.restore_ms = elapsed_ms(restore_start);
        if (!ok) {
            if (!is_cancelled())
                out.report.reasons.push_back(Reason{"cache-corrupt", {}, {}, restore_error});
            return false;
        }
        if (is_cancelled()) return false;
        out.report.artifacts_restored = static_cast<long long>(artifacts);
        out.report.bytes_read += static_cast<long long>(bytes_read);
        out.report.bytes_written += static_cast<long long>(bytes_written);
        TaskState state;
        state.task = node.name;
        state.key = fp.key;
        state.platform = fp.platform;
        state.cwd = fp.cwd;
        state.command_sha = fp.command_sha;
        state.script_sha = fp.script_sha;
        state.script_content_sha = fp.script_content_sha;
        state.args_sha = fp.args_sha;
        state.config_sha = fp.config_sha;
        state.env_hashes = fp.env_hashes;
        state.env_input_hashes = fp.env_input_hashes;
        state.toolchain_hashes = fp.toolchain_hashes;
        state.external_hashes = fp.external_hashes;
        state.dependencies = fp.dependencies;
        state.content_dependencies = fp.content_dependencies;
        state.inputs = fp.inputs;
        state.outputs = manifest.outputs;
        refresh_output_signatures(root_, state.outputs);
        state.last_success_unix = std::to_string(unix_seconds());
        state.last_duration_ms = manifest.original_duration_ms;
        std::string state_write_error;
        if (!write_task_state(root_, state, state_write_error)) diagnostic(state_write_error);
        if (allow_local_touch && runtime_.local_write) {
            std::string touch_error;
            cache_.touch_entry(fp.key, unix_seconds(), touch_error);
        }
        out.report.status = "cache-hit";
        out.report.action = "restore";
        out.report.source = restore_source;
        out.report.original_duration_ms = manifest.original_duration_ms;
        out.report.estimated_saved_ms = manifest.original_duration_ms;
        out.report.duration_ms = elapsed();
        out.report.success = true;
        out.report.exit_code = 0;
        out.success = true;
        out.result_fingerprint = result_fingerprint_from_outputs(fp.key, manifest.outputs);
        out.content_fingerprint = content_fingerprint_from_outputs(manifest.outputs);
        restored = true;
        return true;
    };

    auto invalidate_entry = [&]() {
        if (!use_cache || !runtime_.local_write) return;
        std::string remove_error;
        cache_.remove_entry(fp.key, remove_error);
    };

    if (use_cache) {
        const Clock::time_point lookup_start = Clock::now();
        std::string lock_error;
        const long long wait_begin = unix_nanoseconds();
        bool acquired = key_lock.try_lock(cache_.key_lock_path(fp.key), LockMode::Exclusive, lock_error);
        bool contended = false;
        if (!acquired && lock_error.empty()) {
            contended = true;
            if (!key_lock.lock(cache_.key_lock_path(fp.key), LockMode::Exclusive,
                               cancelled_cb, lock_error)) {
                if (is_cancelled())
                    return finish_failure("task cancelled", build_cancel::exit_code(), "cancelled");
                diagnostic("task cache lock unavailable for '" + node.name + "': " + lock_error);
                use_cache = false;
            } else {
                acquired = true;
            }
        } else if (!acquired) {
            diagnostic("task cache lock unavailable for '" + node.name + "': " + lock_error);
            use_cache = false;
        }
        key_held = acquired && key_lock.held();
        if (key_held) {
            if (!contended && runtime_.local_write) cache_.clear_failure(fp.key);
            if (cache_lookup) {
                CacheManifest manifest;
                std::string load_error;
                if (!contended) {
                    // fall through to the shared lookup below
                } else {
                    // A producer finished while we waited.
                    if (load_manifest_checked(manifest, load_error)) {
                        bool restored = false;
                        restore_manifest(manifest, true, restored, cache_, cache_.source_name(), runtime_.local_write);
                        if (is_cancelled()) {
                            remove_task_state(root_, node.name);
                            return finish_failure("task cancelled", build_cancel::exit_code(), "cancelled");
                        }
                        if (restored) {
                            out.report.cache_lookup_ms = elapsed_ms(lookup_start);
                            key_held = key_lock.held();
                            return out;
                        }
                        std::string reacquire_error;
                        if (!key_lock.lock(cache_.key_lock_path(fp.key), LockMode::Exclusive,
                                           cancelled_cb, reacquire_error)) {
                            if (is_cancelled())
                                return finish_failure("task cancelled", build_cancel::exit_code(),
                                                      "cancelled");
                            use_cache = false;
                            key_held = false;
                        } else {
                            key_held = true;
                            invalidate_entry();
                        }
                    } else if (!load_error.empty() && load_error != "file does not exist") {
                        invalidate_entry();
                    } else {
                        const auto failure = cache_.read_failure(fp.key);
                        if (failure.present && failure.finished_unix_ns >= wait_begin &&
                            (failure.status == "failed" || failure.status == "cancelled")) {
                            key_lock.unlock();
                            key_held = false;
                            const bool was_cancelled = failure.status == "cancelled";
                            out.report.status = was_cancelled ? "cancelled" : "failed";
                            out.report.exit_code = failure.exit_code > 0 ? failure.exit_code : 1;
                            out.report.error = failure.message.empty()
                                ? "equivalent task failed in another invocation" : failure.message;
                            out.report.reasons.push_back(
                                Reason{"in-flight-failed", {}, node.name, failure.message});
                            out.report.duration_ms = elapsed();
                            out.success = false;
                            return out;
                        }
                        if (runtime_.local_write) cache_.clear_failure(fp.key);
                    }
                }
            }
            if (key_held && cache_lookup) {
                CacheManifest manifest;
                std::string load_error;
                if (load_manifest_checked(manifest, load_error)) {
                    bool restored = false;
                    restore_manifest(manifest, true, restored, cache_, cache_.source_name(), runtime_.local_write);
                    if (is_cancelled()) {
                        remove_task_state(root_, node.name);
                        return finish_failure("task cancelled", build_cancel::exit_code(), "cancelled");
                    }
                    if (restored) {
                        out.report.cache_lookup_ms = elapsed_ms(lookup_start);
                        key_held = key_lock.held();
                        return out;
                    }
                    std::string reacquire_error;
                    if (!key_lock.lock(cache_.key_lock_path(fp.key), LockMode::Exclusive,
                                       cancelled_cb, reacquire_error)) {
                        if (is_cancelled())
                            return finish_failure("task cancelled", build_cancel::exit_code(),
                                                  "cancelled");
                        use_cache = false;
                        key_held = false;
                    } else {
                        key_held = true;
                        invalidate_entry();
                    }
                } else if (!load_error.empty() && load_error != "file does not exist") {
                    out.report.reasons.push_back(Reason{"cache-corrupt", {}, {}, load_error});
                    invalidate_entry();
                }
            }
        }
        out.report.cache_lookup_ms = elapsed_ms(lookup_start);
    }

    if (task.cache && cache_enabled_ && !options_.force && remote_ &&
        remote_->read_enabled() && key_held && !is_cancelled()) {
        const Clock::time_point remote_lookup_start = Clock::now();
        CacheManifest remote_manifest;
        bool found = false;
        std::string remote_error;
        const bool lookup_ok = remote_->get_manifest(fp.key, remote_manifest, found, remote_error);
        if (!lookup_ok) {
            out.report.reasons.push_back(Reason{"remote-cache-unavailable", {}, {}, remote_error});
            diagnostic("remote cache lookup failed for '" + node.name + "': " + remote_error);
            if (remote_->strict() && !is_cancelled())
                return mark_failed("remote cache required but unavailable: " + remote_error, 1, "failed");
        } else if (found) {
            std::string validation_error;
            if (!validate_loaded_manifest(remote_manifest, validation_error)) {
                out.report.reasons.push_back(
                    Reason{"remote-cache-invalid", {}, {}, validation_error});
                diagnostic("remote cache manifest rejected for '" + node.name + "': " +
                           validation_error);
                if (remote_->strict() && !is_cancelled())
                    return mark_failed("remote cache manifest rejected: " + validation_error,
                                       1, "failed");
            } else {
                std::unique_ptr<TaskCache> temp_cache;
                fs::path temp_root;
                TaskCache* restore_cache = &cache_;
                bool allow_touch = runtime_.local_write;
                if (!runtime_.local_write) {
                    const unsigned long long pid_token =
#ifdef _WIN32
                        static_cast<unsigned long long>(GetCurrentProcessId());
#else
                        static_cast<unsigned long long>(getpid());
#endif
                    const auto id = runner_temp_counter.fetch_add(1, std::memory_order_relaxed);
                    temp_root = root_ / ".nift" / "tasks" /
                        ("remote-restore-" + std::to_string(pid_token) + "-" + std::to_string(id));
                    temp_cache.reset(new TaskCache(temp_root, false, cache_.namespace_id(), 0));
                    restore_cache = temp_cache.get();
                    allow_touch = false;
                }
                bool download_ok = true;
                std::string download_error;
                std::uint64_t downloaded_total = 0;
                for (const auto& entry : remote_manifest.outputs) {
                    if (entry.type != "file") continue;
                    if (runtime_.local_write) {
                        std::string object_error;
                        if (cache_.verify_object(entry.sha256, entry.size, nullptr, object_error))
                            continue;
                    }
                    std::uint64_t downloaded = 0;
                    if (!remote_->get_object_to_cache(entry.sha256, entry.size, *restore_cache,
                                                      download_error, &downloaded)) {
                        download_ok = false;
                        break;
                    }
                    downloaded_total += downloaded;
                }
                out.report.bytes_downloaded += static_cast<long long>(downloaded_total);
                auto cleanup_temp = [&]() {
                    if (temp_cache) {
                        std::error_code cleanup_ec;
                        fs::remove_all(temp_root, cleanup_ec);
                        temp_cache.reset();
                    }
                };
                if (!download_ok) {
                    cleanup_temp();
                    out.report.reasons.push_back(
                        Reason{"remote-cache-invalid", {}, {}, download_error});
                    diagnostic("remote cache download failed for '" + node.name + "': " +
                               download_error);
                    if (remote_->strict() && !is_cancelled())
                        return mark_failed("remote cache artifact retrieval failed: " +
                                           download_error, 1, "failed");
                } else {
                    if (runtime_.local_write) {
                        std::string local_publish_error;
                        if (!cache_.write_manifest(remote_manifest, local_publish_error))
                            diagnostic("cannot cache remote manifest locally for '" + node.name +
                                       "': " + local_publish_error);
                    }
                    bool restored = false;
                    restore_manifest(remote_manifest, false, restored, *restore_cache,
                                     "remote", allow_touch);
                    cleanup_temp();
                    if (is_cancelled()) {
                        remove_task_state(root_, node.name);
                        return finish_failure("task cancelled", build_cancel::exit_code(),
                                              "cancelled");
                    }
                    if (restored) {
                        const long long remote_elapsed = elapsed_ms(remote_lookup_start);
                        out.report.cache_lookup_ms += remote_elapsed;
                        out.report.remote_lookup_ms += remote_elapsed;
                        out.report.remote_hit = true;
                        key_held = key_lock.held();
                        return out;
                    }
                    invalidate_entry();
                    out.report.reasons.push_back(
                        Reason{"remote-cache-invalid", {}, {}, "restored remote result failed validation"});
                    if (remote_->strict() && !is_cancelled())
                        return mark_failed("remote cache result could not be restored", 1, "failed");
                }
            }
        }
        const long long remote_elapsed = elapsed_ms(remote_lookup_start);
        out.report.cache_lookup_ms += remote_elapsed;
        out.report.remote_lookup_ms += remote_elapsed;
    }

    if (is_cancelled())
        return finish_failure("task cancelled", build_cancel::exit_code(), "cancelled");

    fs::path working_directory = root_;
    if (!task.cwd.empty()) working_directory = root_ / task.cwd;
    std::error_code cwd_ec;
    if (!fs::exists(working_directory, cwd_ec) || !fs::is_directory(working_directory, cwd_ec))
        return finish_failure("task working directory does not exist: " +
                              (task.cwd.empty() ? std::string(".") : task.cwd), 1, "failed");
    if (!filesystem::path_within(root_, working_directory))
        return finish_failure("task working directory escapes the project: " + task.cwd, 1, "failed");

    ProcessSpec spec;
    std::vector<std::string> effective_args = task.args;
    effective_args.insert(effective_args.end(), node.forwarded.begin(), node.forwarded.end());
    std::string execution_error;
    if (task.is_script()) {
        const fs::path script_path = root_ / task.script;
        if (!filesystem::file_exists(script_path))
            return finish_failure("script does not exist: " + task.script, 1, "failed");
        spec.program = self_executable_.empty() ? "nift" : self_executable_;
        spec.args.push_back(script_path.lexically_normal().generic_string());
        spec.args.insert(spec.args.end(), effective_args.begin(), effective_args.end());
    } else {
        std::string command = task.command;
        bool positional = false;
        if (!append_command_arguments(node.name, command, effective_args, spec, positional,
                                      execution_error))
            return finish_failure(execution_error, 1, "failed");
#ifdef _WIN32
        spec.program = "cmd.exe";
        std::string shell;
        if (!nift_find_executable("cmd.exe", shell)) shell = "cmd.exe";
        spec.raw_command_line = "\"" + shell + "\" /D /S /C \"" + command + "\"";
#else
        spec.program = "/bin/sh";
        if (positional) {
            spec.args.insert(spec.args.begin(), "-c");
            spec.args.insert(spec.args.begin() + 1, command);
        } else {
            spec.args = {"-c", command};
        }
#endif
    }
    spec.own_process_group = true;
    spec.cwd = working_directory;
    for (const auto& item : task.env) spec.env[item.first] = item.second;
    std::string final_stack;
    for (const auto& entry : outer_stack) final_stack += entry + "\n";
    for (const auto& name : build_chain()) final_stack += task_identity(root_, name) + "\n";
    final_stack += identity;
    spec.env["NIFT_TASK_STACK"] = final_stack;

    const fs::path log_dir = root_ / ".nift" / "tasks" / "tmp";
    std::error_code log_ec;
    fs::create_directories(log_dir, log_ec);
    if (log_ec)
        return finish_failure("cannot create task temporary directory: " + log_ec.message(), 1, "failed");
    const unsigned long long pid_token =
#ifdef _WIN32
        static_cast<unsigned long long>(GetCurrentProcessId());
#else
        static_cast<unsigned long long>(getpid());
#endif
    const auto temp_id = runner_temp_counter.fetch_add(1, std::memory_order_relaxed);
    const fs::path stdout_path = log_dir / ("stdout-" + std::to_string(pid_token) + "-" + std::to_string(temp_id));
    const fs::path stderr_path = log_dir / ("stderr-" + std::to_string(pid_token) + "-" + std::to_string(temp_id));
    spec.stdout_path = stdout_path.string();
    spec.stderr_path = stderr_path.string();

    clear_input_caches();
    const Clock::time_point execute_start = Clock::now();
    const ProcessResult result = nift_run_process(spec, false, false);
    clear_input_caches();
    const long long execute_ms = elapsed_ms(execute_start);
    out.report.execute_ms = execute_ms;

    bool stdout_truncated = false, stderr_truncated = false;
    out.report.stdout_log = read_log_capture(stdout_path, kLogCaptureLimit, stdout_truncated);
    out.report.stderr_log = read_log_capture(stderr_path, kLogCaptureLimit, stderr_truncated);
    out.report.stdout_truncated = stdout_truncated;
    out.report.stderr_truncated = stderr_truncated;
    if (!options_.json) {
        stream_log_file(stdout_path, std::cout);
        stream_log_file(stderr_path, std::cerr);
    }
    std::error_code remove_ec;
    fs::remove(stdout_path, remove_ec);
    remove_ec.clear();
    fs::remove(stderr_path, remove_ec);

    if (is_cancelled())
        return mark_failed("task cancelled", build_cancel::exit_code(), "cancelled");
    if (!result.launched || result.exit_code != 0) {
        const std::string message = !result.launched
            ? (result.error.empty() ? "task failed to launch" : result.error)
            : "task exited with status " + std::to_string(result.exit_code);
        const int code = result.exit_code > 0 ? result.exit_code : 1;
        return mark_failed(message, code, "failed");
    }
    // Revalidate the complete fingerprint after execution: an input, script or
    // environment change racing with the task must not publish a mismatched
    // result under the pre-execution key.
    {
        TaskReport recheck_report;
        Fingerprint recheck_fp;
        std::string recheck_error;
        if (!compute_fingerprint(node, previous_state, has_previous, recheck_report,
                                 recheck_fp, recheck_error))
            return mark_failed("cannot revalidate task inputs after execution: " + recheck_error,
                               1, "failed");
        if (recheck_fp.key != fp.key)
            return mark_failed("task inputs changed during execution; result not cached",
                               1, "failed");
    }

    const Clock::time_point collect_start = Clock::now();
    std::vector<OutputEntry> outputs;
    std::uint64_t published_bytes = 0;
    std::string collect_error, skip_reason;
    bool publish_objects = task.cache && use_cache && key_held && runtime_.local_write;
    FileLock publish_lock;
    bool publish_lock_held = false;
    if (publish_objects) {
        // Prevent cache maintenance from garbage-collecting objects while the
        // task is publishing its result, before the manifest references them.
        std::string publish_lock_error;
        if (publish_lock.try_lock(cache_.maintenance_lock_path(), LockMode::Shared,
                                  publish_lock_error) ||
            publish_lock.lock(cache_.maintenance_lock_path(), LockMode::Shared,
                              cancelled_cb, publish_lock_error)) {
            publish_lock_held = true;
        } else {
            diagnostic("cannot lock task cache maintenance for '" + node.name + "': " +
                       publish_lock_error);
            publish_objects = false;
        }
    }
    if (is_cancelled())
        return mark_failed("task cancelled", build_cancel::exit_code(), "cancelled");
    SnapshotStatus snapshot = SnapshotStatus::Ok;
    if (!task.outputs.empty()) {
        snapshot = collect_outputs(root_, task, publish_objects ? &cache_ : nullptr,
                                   publish_objects, outputs, published_bytes,
                                   collect_error, skip_reason, cache_.root());
    }
    out.report.hashing_ms += elapsed_ms(collect_start);
    out.report.collect_ms += elapsed_ms(collect_start);
    out.report.bytes_written += static_cast<long long>(published_bytes);
    if (is_cancelled())
        return mark_failed("task cancelled", build_cancel::exit_code(), "cancelled");
    if (snapshot == SnapshotStatus::MissingLiteralOutput || snapshot == SnapshotStatus::IoError)
        return mark_failed(collect_error.empty() ? "failed to collect task outputs" : collect_error,
                           1, "failed");
    if (snapshot == SnapshotStatus::Unsafe) {
        if (is_cancelled())
            return mark_failed("task cancelled", build_cancel::exit_code(), "cancelled");
        diagnostic(skip_reason.empty() ? "task outputs cannot be cached safely" : skip_reason);
        remove_task_state(root_, node.name);
        out.report.status = "executed";
        out.report.action = "execute";
        out.report.source = "execution";
        out.report.exit_code = 0;
        out.report.duration_ms = elapsed();
        out.report.success = true;
        out.success = true;
        out.result_fingerprint = result_fingerprint_from_outputs(fp.key, outputs) + ":unwritten";
        out.content_fingerprint = content_fingerprint_from_outputs(outputs) + ":unwritten";
        return out;
    }

    if (!task.outputs.empty()) {
        if (is_cancelled())
            return mark_failed("task cancelled", build_cancel::exit_code(), "cancelled");
        std::string stale_error;
        if (!remove_stale_outputs(root_, task,
                                  has_previous ? previous_state.outputs
                                               : std::vector<OutputEntry>{},
                                  outputs, stale_error))
            return mark_failed(stale_error, 1, "failed");
        clear_input_caches();
        if (is_cancelled())
            return mark_failed("task cancelled", build_cancel::exit_code(), "cancelled");
    }

    bool manifest_published = false;
    const bool want_local_publish = task.cache && use_cache && key_held &&
                                    publish_lock_held && runtime_.local_write && !is_cancelled();
    const bool want_remote_publish = task.cache && cache_enabled_ && key_held && remote_ &&
                                     remote_->write_enabled() && !is_cancelled();
    if (want_local_publish || want_remote_publish) {
        const Clock::time_point publish_start = Clock::now();
        CacheManifest manifest;
        manifest.key = fp.key;
        manifest.task = node.name;
        manifest.platform = fp.platform;
        manifest.command_sha = fp.command_sha.empty() ? fp.script_sha : fp.command_sha;
        manifest.config_sha = fp.config_sha;
        manifest.original_duration_ms = execute_ms;
        manifest.exit_code = 0;
        manifest.outputs = outputs;
        manifest.outputless = outputs.empty();
        manifest.created_unix = std::to_string(unix_seconds());
        if (config_.task_cache_retain_logs) {
            manifest.stdout_log = out.report.stdout_log;
            manifest.stderr_log = out.report.stderr_log;
            manifest.stdout_truncated = stdout_truncated;
            manifest.stderr_truncated = stderr_truncated;
            trim_log(manifest.stdout_log, kLogCaptureLimit, manifest.stdout_truncated);
            trim_log(manifest.stderr_log, kLogCaptureLimit, manifest.stderr_truncated);
        }
        const Clock::time_point remote_publish_start = Clock::now();
        if (want_remote_publish) {
            bool upload_ok = true;
            bool conflict = false;
            std::string upload_error;
            std::set<std::string> attempted;
            for (const auto& entry : manifest.outputs) {
                if (entry.type != "file") continue;
                if (!attempted.insert(entry.sha256).second) continue;
                bool uploaded = false;
                std::uint64_t uploaded_bytes = 0;
                const fs::path source = root_ / entry.path;
                if (!remote_->put_object(entry.sha256, source, upload_error,
                                         &uploaded, &uploaded_bytes)) {
                    upload_ok = false;
                    break;
                }
                if (uploaded) out.report.bytes_uploaded += static_cast<long long>(uploaded_bytes);
            }
            if (upload_ok) {
                if (!remote_->put_manifest(manifest, conflict, upload_error))
                    upload_ok = false;
            }
            if (!upload_ok) {
                if (conflict) {
                    out.report.remote_publish_conflict = true;
                    out.report.publish_ms += elapsed_ms(publish_start);
                    out.report.reasons.push_back(
                        Reason{"remote-cache-conflict", {}, {}, upload_error});
                    if (publish_lock_held) publish_lock.unlock();
                    return mark_failed(upload_error, 1, "failed");
                }
                out.report.reasons.push_back(
                    Reason{"remote-cache-publish-failed", {}, {}, upload_error});
                diagnostic("remote cache publication failed for '" + node.name + "': " +
                           upload_error);
                if (remote_->strict() && !is_cancelled()) {
                    out.report.publish_ms += elapsed_ms(publish_start);
                    out.report.reasons.back().type = "remote-cache-publish-failed";
                    if (publish_lock_held) publish_lock.unlock();
                    return mark_failed("remote cache publication failed: " + upload_error,
                                       1, "failed");
                }
            }
        }
        if (want_remote_publish)
            out.report.remote_publish_ms += elapsed_ms(remote_publish_start);
        if (want_local_publish) {
            std::string publish_error;
            if (!cache_.write_manifest(manifest, publish_error))
                diagnostic("cannot publish task cache entry for '" + node.name + "': " +
                           publish_error);
            else {
                manifest_published = true;
                cache_.clear_failure(fp.key);
                cache_.touch_entry(fp.key, unix_seconds(), publish_error);
            }
        }
        if (publish_lock_held) {
            publish_lock.unlock();
            publish_lock_held = false;
        }
        out.report.publish_ms += elapsed_ms(publish_start);
        if (is_cancelled()) {
            if (manifest_published) invalidate_entry();
            return mark_failed("task cancelled", build_cancel::exit_code(), "cancelled");
        }
    }

    if (task.cache || !task.inputs.empty() || !task.outputs.empty()) {
        if (is_cancelled()) {
            if (manifest_published) invalidate_entry();
            return mark_failed("task cancelled", build_cancel::exit_code(), "cancelled");
        }
        TaskState state;
        state.task = node.name;
        state.key = fp.key;
        state.platform = fp.platform;
        state.cwd = fp.cwd;
        state.command_sha = fp.command_sha;
        state.script_sha = fp.script_sha;
        state.script_content_sha = fp.script_content_sha;
        state.args_sha = fp.args_sha;
        state.config_sha = fp.config_sha;
        state.env_hashes = fp.env_hashes;
        state.env_input_hashes = fp.env_input_hashes;
        state.toolchain_hashes = fp.toolchain_hashes;
        state.external_hashes = fp.external_hashes;
        state.dependencies = fp.dependencies;
        state.content_dependencies = fp.content_dependencies;
        state.inputs = fp.inputs;
        state.outputs = outputs;
        refresh_output_signatures(root_, state.outputs);
        state.last_success_unix = std::to_string(unix_seconds());
        state.last_duration_ms = execute_ms;
        std::string state_write_error;
        if (!write_task_state(root_, state, state_write_error)) diagnostic(state_write_error);
    }
    if (is_cancelled()) {
        if (manifest_published) invalidate_entry();
        return mark_failed("task cancelled", build_cancel::exit_code(), "cancelled");
    }

    out.report.status = "executed";
    out.report.action = "execute";
    out.report.source = "execution";
    out.report.exit_code = 0;
    out.report.duration_ms = elapsed();
    out.report.success = true;
    out.success = true;
    out.result_fingerprint = result_fingerprint_from_outputs(fp.key, outputs);
    out.content_fingerprint = content_fingerprint_from_outputs(outputs);
    return out;
}

namespace {

json::Document reason_to_json(const Reason& reason) {
    json::Document d = json::Document::make_object();
    d["type"] = reason.type;
    if (!reason.path.empty()) d["path"] = reason.path;
    if (!reason.name.empty()) d["name"] = reason.name;
    if (!reason.message.empty()) d["message"] = reason.message;
    return d;
}

json::Document report_to_json(const TaskReport& report) {
    json::Document d = json::Document::make_object();
    d["task"] = report.task;
    d["status"] = report.status;
    d["cacheable"] = report.cacheable;
    if (!report.source.empty()) d["source"] = report.source;
    if (!report.action.empty()) d["action"] = report.action;
    if (!report.cache_key.empty()) d["cache_key"] = report.cache_key;
    d["exit_code"] = report.exit_code;
    d["duration_ms"] = static_cast<double>(report.duration_ms);
    d["original_duration_ms"] = static_cast<double>(report.original_duration_ms);
    d["estimated_saved_ms"] = static_cast<double>(report.estimated_saved_ms);
    d["artifacts_restored"] = static_cast<double>(report.artifacts_restored);
    d["bytes_read"] = static_cast<double>(report.bytes_read);
    d["bytes_written"] = static_cast<double>(report.bytes_written);
    d["queue_ms"] = static_cast<double>(report.queue_ms);
    d["started_ms"] = static_cast<double>(report.started_ms);
    d["finished_ms"] = static_cast<double>(report.finished_ms);
    d["hashing_ms"] = static_cast<double>(report.hashing_ms);
    d["toolchain_ms"] = static_cast<double>(report.toolchain_ms);
    d["input_ms"] = static_cast<double>(report.input_ms);
    d["collect_ms"] = static_cast<double>(report.collect_ms);
    d["execute_ms"] = static_cast<double>(report.execute_ms);
    d["cache_lookup_ms"] = static_cast<double>(report.cache_lookup_ms);
    d["remote_lookup_ms"] = static_cast<double>(report.remote_lookup_ms);
    d["restore_ms"] = static_cast<double>(report.restore_ms);
    d["publish_ms"] = static_cast<double>(report.publish_ms);
    d["remote_publish_ms"] = static_cast<double>(report.remote_publish_ms);
    d["bytes_downloaded"] = static_cast<double>(report.bytes_downloaded);
    d["bytes_uploaded"] = static_cast<double>(report.bytes_uploaded);
    if (report.remote_hit) d["remote_hit"] = true;
    if (report.remote_publish_conflict) d["remote_publish_conflict"] = true;
    d["schema_version"] = 2;
    json::Document deps = json::Document::make_array();
    for (const auto& dep : report.dependencies) deps.push_back(dep);
    d["dependencies"] = deps;
    if (!report.reasons.empty()) {
        json::Document reasons = json::Document::make_array();
        for (const auto& reason : report.reasons) reasons.push_back(reason_to_json(reason));
        d["reasons"] = reasons;
    }
    if (!report.error.empty()) d["error"] = report.error;
    if (!report.stdout_log.empty()) d["stdout"] = report.stdout_log;
    if (!report.stderr_log.empty()) d["stderr"] = report.stderr_log;
    if (report.stdout_truncated) d["stdout_truncated"] = true;
    if (report.stderr_truncated) d["stderr_truncated"] = true;
    return d;
}

void print_explanation(const TaskReport& report) {
    std::cerr << console::dim("task " + report.task + ": " + report.status +
                              (report.source.empty() ? "" : " (" + report.source + ")"));
    if (report.original_duration_ms > 0)
        std::cerr << console::dim(" original=" + std::to_string(report.original_duration_ms) + "ms");
    std::cerr << "\n";
    for (const auto& reason : report.reasons) {
        std::cerr << "  - " << reason.type;
        if (!reason.path.empty()) std::cerr << " " << reason.path;
        if (!reason.name.empty()) std::cerr << " " << reason.name;
        if (!reason.message.empty()) std::cerr << ": " << reason.message;
        std::cerr << "\n";
    }
}

bool parse_run_options(int argc, char** argv, int start_index, const Config& config,
                       RunOptions& options, std::string& error, bool& want_help) {
    (void)config;
    want_help = false;
    bool literal = false;
    std::vector<std::string> positional;
    std::vector<std::string> after;
    for (int i = start_index; i < argc; ++i) {
        const std::string arg = argv[i];
        if (!literal && arg == "--") { literal = true; continue; }
        if (!literal) {
            if (arg == "--force") { options.force = true; continue; }
            if (arg == "--dry-run") { options.dry_run = true; continue; }
            if (arg == "--explain") { options.explain = true; continue; }
            if (arg == "--json") { options.json = true; continue; }
            if (arg == "--no-cache") { options.no_cache = true; continue; }
            if (arg == "--affected") { options.affected = true; continue; }
            if (arg == "--all-projects") { options.all_projects = true; continue; }
            if (arg == "--staged") { options.affected_staged = true; continue; }
            if (arg == "--unstaged") { options.affected_unstaged = true; continue; }
            if (arg == "--profile") { options.profile = true; continue; }
            if (arg.rfind("--profile=", 0) == 0) {
                options.profile = true;
                options.profile_path = arg.substr(10);
                if (options.profile_path.empty()) { error = "--profile requires a path"; return false; }
                continue;
            }
            if (arg == "--trace" || arg.rfind("--trace=", 0) == 0) {
                if (arg == "--trace") {
                    if (i + 1 >= argc) { error = "--trace requires a path"; return false; }
                    options.trace_path = argv[++i];
                } else {
                    options.trace_path = arg.substr(8);
                    if (options.trace_path.empty()) { error = "--trace requires a path"; return false; }
                }
                options.profile = true;
                continue;
            }
            if (arg == "--project" || arg.rfind("--project=", 0) == 0) {
                std::string value;
                if (arg == "--project") {
                    if (i + 1 >= argc) { error = "--project requires a name or pattern"; return false; }
                    value = argv[++i];
                } else {
                    value = arg.substr(10);
                }
                if (value.empty()) { error = "--project requires a name or pattern"; return false; }
                options.project_filters.push_back(value);
                continue;
            }
            if (arg == "--projects" || arg.rfind("--projects=", 0) == 0) {
                std::string value;
                if (arg == "--projects") {
                    if (i + 1 >= argc) { error = "--projects requires project names or patterns"; return false; }
                    value = argv[++i];
                } else {
                    value = arg.substr(11);
                }
                if (value.empty()) { error = "--projects requires project names or patterns"; return false; }
                std::size_t start = 0;
                while (start <= value.size()) {
                    const std::size_t comma = value.find(',', start);
                    const std::size_t end = comma == std::string::npos ? value.size() : comma;
                    std::string item = value.substr(start, end - start);
                    while (!item.empty() && (item.front() == ' ' || item.front() == '\t')) item.erase(item.begin());
                    while (!item.empty() && (item.back() == ' ' || item.back() == '\t')) item.pop_back();
                    if (item.empty()) { error = "--projects contains an empty pattern"; return false; }
                    options.project_filters.push_back(item);
                    if (comma == std::string::npos) break;
                    start = comma + 1;
                }
                continue;
            }
            if (arg == "--base" || arg.rfind("--base=", 0) == 0) {
                if (arg == "--base") {
                    if (i + 1 >= argc || std::string(argv[i + 1]).empty()) {
                        error = "--base requires a revision"; return false;
                    }
                    options.affected_base = argv[++i];
                } else {
                    options.affected_base = arg.substr(7);
                    if (options.affected_base.empty()) { error = "--base requires a revision"; return false; }
                }
                continue;
            }
            if (arg == "--head" || arg.rfind("--head=", 0) == 0) {
                if (arg == "--head") {
                    if (i + 1 >= argc || std::string(argv[i + 1]).empty()) {
                        error = "--head requires a revision"; return false;
                    }
                    options.affected_head = argv[++i];
                } else {
                    options.affected_head = arg.substr(7);
                    if (options.affected_head.empty()) { error = "--head requires a revision"; return false; }
                }
                continue;
            }
            if (arg == "--changed-files" || arg.rfind("--changed-files=", 0) == 0) {
                if (arg == "--changed-files") {
                    if (i + 1 >= argc || std::string(argv[i + 1]).empty()) {
                        error = "--changed-files requires a path or -"; return false;
                    }
                    options.changed_files_path = argv[++i];
                } else {
                    options.changed_files_path = arg.substr(16);
                    if (options.changed_files_path.empty()) {
                        error = "--changed-files requires a path or -"; return false;
                    }
                }
                continue;
            }
            if (arg == "--keep-going") { options.keep_going = true; options.fail_fast = false; continue; }
            if (arg == "--fail-fast") { options.fail_fast = true; options.keep_going = false; continue; }
            if (arg == "--list") { options.list_only = true; continue; }
            if (arg == "--graph") { options.graph_only = true; continue; }
            if (arg == "--roots" || arg == "--multi-root") { options.roots_mode = true; continue; }
            if (arg == "--help" || arg == "-h") { want_help = true; continue; }
            if (arg.rfind("--jobs=", 0) == 0) {
                if (!parse_positive_int(arg.substr(7), 1, 4096, options.workers)) {
                    error = "--jobs must be an integer between 1 and 4096";
                    return false;
                }
                continue;
            }
            if (arg == "--jobs" || arg == "--workers") {
                if (i + 1 >= argc || !parse_positive_int(argv[i + 1], 1, 4096, options.workers)) {
                    error = arg + " requires an integer between 1 and 4096";
                    return false;
                }
                ++i;
                continue;
            }
            if (arg.rfind("--workers=", 0) == 0) {
                if (!parse_positive_int(arg.substr(10), 1, 4096, options.workers)) {
                    error = "--workers must be an integer between 1 and 4096";
                    return false;
                }
                continue;
            }
            if (arg.rfind("--cache=", 0) == 0) {
                options.cache_policy = arg.substr(8);
                if (options.cache_policy.empty()) {
                    error = "--cache requires a policy such as local:rw,remote:r";
                    return false;
                }
                continue;
            }
            if (arg.rfind("--cache-dir=", 0) == 0) {
                options.cache_dir_override = arg.substr(12);
                if (options.cache_dir_override.empty()) {
                    error = "--cache-dir requires a path";
                    return false;
                }
                continue;
            }
            if (arg == "--cache-dir") {
                if (i + 1 >= argc || std::string(argv[i + 1]).empty()) {
                    error = "--cache-dir requires a path";
                    return false;
                }
                options.cache_dir_override = argv[++i];
                continue;
            }
        }
        if (literal) after.push_back(arg);
        else positional.push_back(arg);
    }
    if (positional.empty()) {
        if (options.roots_mode && !after.empty()) {
            error = "--roots requires at least one task name";
            return false;
        }
        options.forwarded = after;
        return true;
    }
    if (options.roots_mode) {
        options.roots = positional;
        if (!after.empty()) {
            if (positional.size() != 1) {
                error = "cannot forward arguments to multiple root tasks";
                return false;
            }
            options.forwarded = after;
        }
        return true;
    }
    // Backward compatibility: `nift run <task> [args...]` always runs one task
    // and forwards remaining positional words, even if a word matches another
    // configured task name. Multiple roots require --roots.
    options.roots.push_back(positional.front());
    for (std::size_t i = 1; i < positional.size(); ++i) options.forwarded.push_back(positional[i]);
    options.forwarded.insert(options.forwarded.end(), after.begin(), after.end());
    return true;
}

std::string task_summary(const TaskDefinition& task) {
    if (!task.description.empty()) return task.description;
    if (task.has_command()) return task.command;
    return "script " + task.script;
}

bool project_selected(const Config& config, const RunOptions& options,
                      const TaskDefinition& task) {
    (void)config;
    if (options.all_projects) return true;
    if (options.project_filters.empty()) return true;
    if (task.project_id.empty()) return true;
    for (const auto& filter : options.project_filters) {
        if (filter == task.project_id || filter == task.project_path ||
            match_relative_pattern(filter, task.project_id) ||
            match_relative_pattern(filter, task.project_path))
            return true;
    }
    return false;
}

bool resolve_requested_roots(const Config& config, const RunOptions& options,
                             std::vector<std::string>& roots, std::string& error) {
    roots.clear();
    const bool filtering = options.all_projects || !options.project_filters.empty();
    for (const auto& requested : options.roots) {
        const auto exact = config.tasks.find(requested);
        if (exact != config.tasks.end()) {
            if (!filtering || exact->second.project_id.empty() ||
                project_selected(config, options, exact->second)) {
                if (std::find(roots.begin(), roots.end(), requested) == roots.end())
                    roots.push_back(requested);
            }
            continue;
        }
        std::vector<std::string> matches;
        const std::size_t colon = requested.rfind(':');
        const std::string base_name = colon == std::string::npos ? requested : requested.substr(colon + 1);
        for (const auto& entry : config.tasks) {
            if (entry.second.project_id.empty()) continue;
            if (entry.first.size() <= base_name.size() ||
                entry.first.compare(entry.first.size() - base_name.size(), base_name.size(), base_name) != 0 ||
                entry.first[entry.first.size() - base_name.size() - 1] != ':')
                continue;
            if (filtering && !project_selected(config, options, entry.second)) continue;
            matches.push_back(entry.first);
        }
        if (matches.empty()) {
            // Preserve the original exact-task unknown diagnostic when there is no
            // workspace-style task match and the requested name contains no ':'
            if (colon != std::string::npos) {
                error = "unknown task '" + requested + "'";
                return false;
            }
            if (!config.workspace_projects.empty() && filtering) {
                error = "no project tasks match '" + requested + "' and the requested project selection";
                return false;
            }
            error = "unknown task '" + requested + "'";
            return false;
        }
        for (const auto& match : matches)
            if (std::find(roots.begin(), roots.end(), match) == roots.end())
                roots.push_back(match);
    }
    return true;
}

std::set<std::string> compute_affected_set(const Config& config,
                                           const std::vector<std::string>& changed_files) {
    std::set<std::string> affected;
    if (changed_files.empty()) return affected;
    std::vector<std::string> all_roots;
    for (const auto& entry : config.tasks) all_roots.push_back(entry.first);
    if (all_roots.empty()) return affected;
    GraphResult all_graph = build_graph(config, all_roots, {});
    bool global_all = false;
    for (const auto& changed : changed_files) {
        if (changed_file_is_workspace_global(config, changed)) {
            global_all = true;
            break;
        }
        // Nift/Git private metadata other than the explicitly handled config
        // files (task state, caches, locks) must never affect task planning.
        if (is_private_task_path(changed)) continue;
        bool matched_any = false;
        bool explicitly_excluded = false;
        bool declared_output = false;
        for (const auto& entry : config.tasks) {
            if (task_matches_changed_file(entry.second, changed)) {
                affected.insert(entry.first);
                matched_any = true;
            }
            if (path_is_excluded(entry.second.inputs, changed)) explicitly_excluded = true;
            if (output_path_allowed(entry.second.outputs, changed)) declared_output = true;
        }
        if (matched_any) continue;
        if (explicitly_excluded || declared_output) continue;
        bool owned_by_project = false;
        if (config.workspace.enabled) {
            for (const auto& project : config.workspace_projects) {
                if (changed == project.path || changed.rfind(project.path + "/", 0) == 0) {
                    owned_by_project = true;
                    for (const auto& entry : config.tasks) {
                        if (entry.second.project_id == project.id) affected.insert(entry.first);
                    }
                    break;
                }
            }
        }
        if (!owned_by_project) {
            global_all = true;
            break;
        }
    }
    if (global_all) {
        for (const auto& entry : config.tasks) affected.insert(entry.first);
    }
    if (!all_graph.ok) return affected;
    std::deque<std::string> queue(affected.begin(), affected.end());
    while (!queue.empty()) {
        const std::string current = queue.front();
        queue.pop_front();
        const auto found = all_graph.index.find(current);
        if (found == all_graph.index.end()) continue;
        for (const auto& dependent : all_graph.nodes[static_cast<std::size_t>(found->second)].dependents) {
            if (affected.insert(dependent).second) queue.push_back(dependent);
        }
    }
    return affected;
}

int list_tasks_cli(const Config& config, const RunOptions& options, bool graph) {
    if (config.tasks.empty() && !options.json) {
        std::cout << "no tasks configured in .nift/config.json\n";
        return 0;
    }
    if (options.json) {
        json::Document d = json::Document::make_object();
        json::Document tasks = json::Document::make_array();
        for (const auto& entry : config.tasks) {
            const auto& task = entry.second;
            json::Document item = json::Document::make_object();
            item["name"] = entry.first;
            if (graph) {
                json::Document deps = json::Document::make_array();
                std::set<std::string> seen;
                for (const auto& dep : task.depends_on)
                    if (seen.insert(dep).second) deps.push_back(dep);
                item["dependsOn"] = deps;
            } else {
                if (!task.description.empty()) item["description"] = task.description;
                if (task.has_command()) item["command"] = task.command;
                if (task.is_script()) item["script"] = task.script;
                item["cache"] = task.cache;
                item["portable"] = task.portable;
                json::Document deps = json::Document::make_array();
                for (const auto& dep : task.depends_on) deps.push_back(dep);
                item["dependsOn"] = deps;
                json::Document inputs = json::Document::make_array();
                for (const auto& input : task.inputs) inputs.push_back(input);
                item["inputs"] = inputs;
                json::Document outputs = json::Document::make_array();
                for (const auto& output : task.outputs) outputs.push_back(output);
                item["outputs"] = outputs;
                if (!task.cwd.empty()) item["cwd"] = task.cwd;
                json::Document env = json::Document::make_array();
                for (const auto& env_item : task.env) env.push_back(env_item.first);
                item["env"] = env;
                json::Document args = json::Document::make_array();
                for (const auto& arg : task.args) args.push_back(arg);
                item["args"] = args;
                json::Document resources = json::Document::make_object();
                resources["cpu"] = task.resources.cpu;
                resources["memoryMb"] = static_cast<double>(task.resources.memory_mb);
                for (const auto& resource : task.resources.named)
                    resources[resource.first] = static_cast<double>(resource.second);
                item["resources"] = resources;
                if (!task.exclusive_resources.empty()) {
                    json::Document exclusive = json::Document::make_array();
                    for (const auto& name : task.exclusive_resources) exclusive.push_back(name);
                    item["exclusiveResources"] = exclusive;
                }
                if (!task.project_id.empty()) item["project"] = task.project_id;
                if (!task.toolchain_refs.empty()) {
                    json::Document refs = json::Document::make_array();
                    for (const auto& ref : task.toolchain_refs) refs.push_back(ref);
                    item["toolchains"] = refs;
                }
                if (!task.external_inputs.empty()) {
                    json::Document refs = json::Document::make_array();
                    for (const auto& ref : task.external_inputs) refs.push_back(ref);
                    item["externalInputs"] = refs;
                }
            }
            tasks.push_back(item);
        }
        d["tasks"] = tasks;
        std::cout << d.dump(2) << "\n";
        return 0;
    }
    if (graph) {
        for (const auto& entry : config.tasks) {
            std::cout << entry.first;
            if (!entry.second.depends_on.empty()) {
                std::cout << " ->";
                std::set<std::string> seen;
                for (const auto& dep : entry.second.depends_on)
                    if (seen.insert(dep).second) std::cout << " " << dep;
            }
            std::cout << "\n";
        }
        return 0;
    }
    std::cout << console::heading("Nift tasks") << "\n\n";
    for (const auto& entry : config.tasks)
        std::cout << "  " << entry.first << "  " << console::dim(task_summary(entry.second)) << "\n";
    return 0;
}

int run_legacy_fast_path(const fs::path& root, const TaskDefinition& task,
                         const std::vector<std::string>& forwarded) {
    const std::string identity = task_identity(root, task.name);
    const auto stack = task_stack();
    std::string chain;
    for (const auto& entry : stack) {
        if (!chain.empty()) chain += " -> ";
        chain += task_display_name(entry);
    }
    for (const auto& entry : stack) {
        if (entry != identity) continue;
        if (!chain.empty()) chain += " -> ";
        chain += task.name;
        console::error("recursive task invocation: " + chain);
        return 1;
    }
    std::string command = task.command;
    ProcessSpec spec;
    std::string arg_error;
    bool positional = false;
    if (!append_command_arguments(task.name, command, forwarded, spec, positional, arg_error)) {
        console::error(arg_error);
        return 1;
    }
    std::string child_stack;
    for (const auto& entry : stack) child_stack += entry + "\n";
    child_stack += identity;
#ifdef _WIN32
    spec.program = "cmd.exe";
    std::string shell;
    if (!nift_find_executable("cmd.exe", shell)) shell = "cmd.exe";
    spec.raw_command_line = "\"" + shell + "\" /D /S /C \"" + command + "\"";
#else
    spec.program = "/bin/sh";
    if (positional) {
        spec.args.insert(spec.args.begin(), "-c");
        spec.args.insert(spec.args.begin() + 1, command);
    } else {
        spec.args = {"-c", command};
    }
#endif
    spec.cwd = root;
    spec.env["NIFT_TASK_STACK"] = child_stack;
    spec.foreground_terminal = true;
    const ProcessResult result = nift_run_process(spec, false, false);
    if (!result.launched) {
        if (!result.error.empty()) console::error(result.error);
        return result.exit_code > 0 ? result.exit_code : 1;
    }
    return result.exit_code;
}

bool parse_cache_mode(const std::string& text, bool& read, bool& write) {
    std::string mode = text;
    std::transform(mode.begin(), mode.end(), mode.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (mode == "off" || mode == "none" || mode == "false") { read = false; write = false; return true; }
    if (mode == "ro" || mode == "r" || mode == "read" || mode == "read-only" || mode == "readonly") {
        read = true; write = false; return true;
    }
    if (mode == "wo" || mode == "w" || mode == "write" || mode == "write-only" || mode == "writeonly") {
        read = false; write = true; return true;
    }
    if (mode == "rw" || mode == "r+w" || mode == "read-write" || mode == "readwrite" ||
        mode == "true") {
        read = true; write = true; return true;
    }
    return false;
}

bool parse_cache_policy_modes(const std::string& policy,
                              std::map<std::string, std::string>& modes,
                              std::string& error) {
    if (policy.empty()) return true;
    std::size_t start = 0;
    while (start <= policy.size()) {
        const std::size_t comma = policy.find(',', start);
        const std::size_t end = comma == std::string::npos ? policy.size() : comma;
        std::string item = policy.substr(start, end - start);
        while (!item.empty() && (item.front() == ' ' || item.front() == '\t')) item.erase(item.begin());
        while (!item.empty() && (item.back() == ' ' || item.back() == '\t')) item.pop_back();
        if (item.empty()) { error = "cache policy contains an empty entry"; return false; }
        const std::size_t separator = item.find_first_of(":=");
        if (separator == std::string::npos) {
            error = "cache policy entry '" + item + "' must be BACKEND:MODE";
            return false;
        }
        std::string backend = item.substr(0, separator);
        std::string mode = item.substr(separator + 1);
        std::transform(backend.begin(), backend.end(), backend.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (backend != "local" && backend != "project" && backend != "shared" &&
            backend != "remote") {
            error = "unknown cache policy backend '" + backend + "'";
            return false;
        }
        bool read = false, write = false;
        if (!parse_cache_mode(mode, read, write)) {
            error = "unknown cache policy mode '" + mode + "'";
            return false;
        }
        modes[backend] = item.substr(separator + 1);
        if (comma == std::string::npos) break;
        start = comma + 1;
    }
    return true;
}

CacheRuntime build_cache_runtime(const fs::path& root, const Config& config,
                                 const RunOptions& options, bool shared_cache,
                                 const std::string& local_namespace,
                                 std::string& error) {
    CacheRuntime runtime;
    std::map<std::string, std::string> modes;
    if (!parse_cache_policy_modes(config.task_cache_policy, modes, error)) return runtime;
    if (!parse_cache_policy_modes(options.cache_policy, modes, error)) return runtime;
    auto mode_for = [&](const std::vector<std::string>& keys) -> std::string {
        for (const auto& key : keys) {
            const auto found = modes.find(key);
            if (found != modes.end()) return found->second;
        }
        return "rw";
    };
    const std::string local_mode = mode_for(shared_cache
        ? std::vector<std::string>{"shared", "local"}
        : std::vector<std::string>{"project", "local"});
    bool local_read = true, local_write = true;
    parse_cache_mode(local_mode, local_read, local_write);
    bool remote_read = true, remote_write = true;
    parse_cache_mode(mode_for({"remote"}), remote_read, remote_write);
    std::string url = config.task_remote_cache_url;
    const char* env_url = std::getenv("NIFT_TASK_CACHE_REMOTE_URL");
    if (env_url != nullptr && *env_url != '\0') url = env_url;
    std::string namespace_id = config.task_remote_cache_namespace;
    const char* env_namespace = std::getenv("NIFT_TASK_CACHE_REMOTE_NAMESPACE");
    if (env_namespace != nullptr && *env_namespace != '\0') namespace_id = env_namespace;
    if (namespace_id.empty()) namespace_id = local_namespace;
    if (!url.empty()) {
        if (url.find('\0') != std::string::npos ||
            !((url.rfind("http://", 0) == 0) || (url.rfind("https://", 0) == 0))) {
            error = "remote cache URL must use http:// or https://";
            return runtime;
        }
        if (url.find('\n') != std::string::npos || url.find('\r') != std::string::npos ||
            url.find(' ') != std::string::npos || url.find('\t') != std::string::npos) {
            error = "remote cache URL contains invalid characters";
            return runtime;
        }
        const std::size_t scheme_end = url.find("://") + 3;
        const std::size_t path_end = url.find_first_of("/?", scheme_end);
        const std::string authority = url.substr(scheme_end, path_end == std::string::npos
            ? std::string::npos : path_end - scheme_end);
        if (authority.find('@') != std::string::npos) {
            error = "remote cache URL must not embed credentials; use an environment token";
            return runtime;
        }
        if (namespace_id.empty() ||
            !std::all_of(namespace_id.begin(), namespace_id.end(), [](unsigned char c) {
                return std::isalnum(c) || c == '.' || c == '_' || c == '-';
            }) || namespace_id.size() > 128) {
            error = "invalid remote cache namespace";
            return runtime;
        }
    }
    runtime.local_read = local_read;
    runtime.local_write = local_write;
    runtime.remote.configured = !url.empty();
    runtime.remote.base_url = url;
    runtime.remote.namespace_id = namespace_id;
    runtime.remote.token_env = config.task_remote_cache_token_env;
    runtime.remote.ca_path = config.task_remote_cache_ca;
    if (!runtime.remote.ca_path.empty() && !fs::path(runtime.remote.ca_path).is_absolute())
        runtime.remote.ca_path = (root / runtime.remote.ca_path).lexically_normal().generic_string();
    runtime.remote.signing_key_env = config.task_remote_cache_signing_key_env;
    runtime.remote.sign_required = config.task_remote_cache_sign_required;
    runtime.remote.strict = config.task_remote_cache_strict;
    runtime.remote.timeout_seconds = config.task_remote_timeout_seconds;
    runtime.remote.retries = config.task_remote_retries;
    runtime.remote.read_enabled = runtime.remote.configured && remote_read;
    runtime.remote.write_enabled = runtime.remote.configured && remote_write;
    if (options.no_cache) {
        runtime.local_read = false;
        runtime.local_write = false;
        runtime.remote.read_enabled = false;
        runtime.remote.write_enabled = false;
    }
    return runtime;
}

bool resolve_cache_settings(const fs::path& root, const Config& config,
                            const RunOptions& options,
                            std::string& cache_root, bool& shared,
                            std::string& namespace_id, long long& max_bytes,
                            std::string& error) {
    std::string configured_dir;
    shared = false;
    if (!options.cache_dir_override.empty()) {
        configured_dir = options.cache_dir_override;
        shared = true;
    } else if (const char* env = std::getenv("NIFT_TASK_CACHE_DIR")) {
        if (env != nullptr && *env != '\0') {
            configured_dir = env;
            shared = true;
        }
    }
    if (configured_dir.empty() && !config.task_cache_dir.empty()) {
        configured_dir = config.task_cache_dir;
        shared = true;
    }
    if (configured_dir.empty() && config.task_cache_worktrees) {
        const std::string shared_dir = task_cache_worktree_shared_directory(root);
        if (!shared_dir.empty()) {
            configured_dir = shared_dir;
            shared = true;
        }
    }
    if (configured_dir.empty()) {
        cache_root = (root / ".nift" / "task-cache").lexically_normal().generic_string();
    } else {
        const fs::path configured(configured_dir);
        cache_root = (configured.is_absolute() ? configured : root / configured)
                         .lexically_normal().generic_string();
    }
    max_bytes = config.task_cache_max_bytes;
    if (const char* env = std::getenv("NIFT_TASK_CACHE_MAX_BYTES")) {
        if (env != nullptr && *env != '\0' && !parse_nonnegative_long(env, max_bytes)) {
            error = "NIFT_TASK_CACHE_MAX_BYTES must be a non-negative integer";
            return false;
        }
    }
    namespace_id = task_namespace_for(root, config.task_cache_namespace);
    if (namespace_id.empty() || namespace_id.find("..") != std::string::npos ||
        namespace_id.find('/') != std::string::npos ||
        namespace_id.find('\\') != std::string::npos) {
        error = "invalid task cache namespace";
        return false;
    }
    return true;
}

int run_tasks_command(int argc, char** argv, const char* self_executable) {
    const Clock::time_point command_start = Clock::now();
    long long config_ms = 0, workspace_ms = 0, graph_ms = 0;
    const fs::path root = find_project_root(true);
    if (root.empty()) {
        console::error("not a Nift project (no .nift/config.json found from " +
                       fs::current_path().generic_string() + ")");
        return 1;
    }
    Config config;
    std::string error;
    const Clock::time_point config_start = Clock::now();
    if (!project_read::load_config(root, config, error)) {
        console::error(error);
        return 1;
    }
    config_ms = elapsed_ms(config_start);
    const Clock::time_point workspace_start = Clock::now();
    if (!expand_workspace_tasks(root, config, error)) {
        console::error(error);
        return 1;
    }
    workspace_ms = elapsed_ms(workspace_start);
    RunOptions options;
    bool want_help = false;
    if (!parse_run_options(argc, argv, 2, config, options, error, want_help)) {
        console::error(error);
        return 1;
    }
    if (want_help) {
        std::cout << "Usage: nift run [options] <task> [args...] [-- args...]\n"
                  << "       nift run <task> <task>...\n"
                  << "Options: --force --dry-run --explain --json --no-cache --keep-going --fail-fast\n"
                  << "         --jobs N --workers N --cache-dir PATH --list --graph\n"
                  << "         --project NAME --projects PATTERNS --all-projects\n"
                  << "         --affected [--base REV] [--head REV] [--staged|--unstaged]\n"
                  << "         --changed-files PATH|-  --profile[=PATH] --trace PATH\n";
        return 0;
    }
    if (options.affected_staged && options.affected_unstaged) {
        console::error("--staged and --unstaged cannot be combined");
        return 1;
    }
    std::vector<std::string> changed_files;
    if (options.affected) {
        AffectedFilesOptions affected_options;
        affected_options.base = options.affected_base;
        affected_options.head = options.affected_head;
        affected_options.staged = options.affected_staged;
        affected_options.unstaged = options.affected_unstaged;
        affected_options.changed_files_path = options.changed_files_path;
        if (!collect_affected_changed_files(root, affected_options, changed_files, error)) {
            console::error(error);
            return 1;
        }
    } else if (!options.changed_files_path.empty() ||
               !options.affected_base.empty() || !options.affected_head.empty() ||
               options.affected_staged || options.affected_unstaged) {
        console::error("--base, --head, --staged, --unstaged and --changed-files require --affected");
        return 1;
    }
    std::set<std::string> affected_set;
    if (options.affected) affected_set = compute_affected_set(config, changed_files);

    auto print_empty_affected = [&]() {
        if (options.json) {
            json::Document d = json::Document::make_object();
            d["schema_version"] = 2;
            d["status"] = "ok";
            d["exit_code"] = 0;
            d["affected"] = true;
            json::Document files = json::Document::make_array();
            for (const auto& file : changed_files) files.push_back(file);
            d["changed_files"] = files;
            d["tasks"] = json::Document::make_array();
            std::cout << d.dump(2) << "\n";
        } else if (!options.list_only) {
            std::cout << "no tasks affected\n";
        }
        return 0;
    };

    if (options.roots.empty() || options.list_only) {
        Config filtered = config;
        for (auto it = filtered.tasks.begin(); it != filtered.tasks.end();) {
            const bool selected = project_selected(filtered, options, it->second);
            const bool affected = !options.affected || affected_set.count(it->first) != 0;
            if (!selected || !affected) it = filtered.tasks.erase(it);
            else ++it;
        }
        return list_tasks_cli(filtered, options, options.graph_only);
    }
    std::vector<std::string> resolved_roots;
    if (!resolve_requested_roots(config, options, resolved_roots, error)) {
        console::error(error);
        if (!config.tasks.empty()) {
            std::cerr << "  available tasks:";
            for (const auto& entry : config.tasks) std::cerr << " " << entry.first;
            std::cerr << "\n";
        }
        return 1;
    }
    if (options.affected) {
        std::vector<std::string> filtered_roots;
        for (const auto& name : resolved_roots)
            if (affected_set.count(name)) filtered_roots.push_back(name);
        resolved_roots = std::move(filtered_roots);
        if (resolved_roots.empty()) return print_empty_affected();
    }
    if (resolved_roots.size() > 1 && !options.forwarded.empty()) {
        console::error("cannot forward arguments to multiple root tasks");
        return 1;
    }
    if (options.graph_only) {
        GraphResult graph = build_graph(config, resolved_roots, options.forwarded);
        if (!graph.ok) {
            console::error(graph.error);
            return 1;
        }
        if (options.json) {
            json::Document d = json::Document::make_object();
            d["schema_version"] = 2;
            if (options.affected) {
                d["affected"] = true;
                json::Document files = json::Document::make_array();
                for (const auto& file : changed_files) files.push_back(file);
                d["changed_files"] = files;
            }
            json::Document nodes = json::Document::make_array();
            for (int idx : graph.topo_order) {
                const auto& node = graph.nodes[static_cast<std::size_t>(idx)];
                json::Document item = json::Document::make_object();
                item["name"] = node.name;
                if (!node.definition->project_id.empty())
                    item["project"] = node.definition->project_id;
                item["dependsOn"] = json::Document::make_array();
                for (const auto& dep : node.deps) item["dependsOn"].push_back(dep);
                if (!node.content_deps.empty()) {
                    item["dependsOnContent"] = json::Document::make_array();
                    for (const auto& dep : node.content_deps) item["dependsOnContent"].push_back(dep);
                }
                nodes.push_back(item);
            }
            d["tasks"] = nodes;
            std::cout << d.dump(2) << "\n";
        } else {
            for (int idx : graph.topo_order) {
                const auto& node = graph.nodes[static_cast<std::size_t>(idx)];
                std::cout << node.name;
                if (!node.deps.empty()) {
                    std::cout << " ->";
                    for (const auto& dep : node.deps) std::cout << " " << dep;
                }
                std::cout << "\n";
            }
        }
        return 0;
    }

    const bool advanced_option = options.force || options.dry_run || options.explain ||
        options.json || options.no_cache || options.keep_going || options.workers != 0 ||
        !options.cache_dir_override.empty() || options.graph_only || options.affected ||
        options.all_projects || !options.project_filters.empty() || options.profile;
    const char* env_cache_limit = std::getenv("NIFT_TASK_CACHE_MAX_BYTES");
    const bool cache_limit_configured = config.task_cache_max_bytes > 0 ||
        (env_cache_limit != nullptr && *env_cache_limit != '\0');
    if (resolved_roots.size() == 1 && !advanced_option && !cache_limit_configured &&
        !config.workspace.enabled) {
        const auto found = config.tasks.find(resolved_roots.front());
        if (found == config.tasks.end()) {
            console::error("unknown task '" + resolved_roots.front() + "'");
            if (!config.tasks.empty()) {
                std::cerr << "  available tasks:";
                for (const auto& entry : config.tasks) std::cerr << " " << entry.first;
                std::cerr << "\n";
            } else {
                std::cerr << "  no tasks are configured in .nift/config.json\n";
            }
            return 1;
        }
        const auto& task = found->second;
        if (task.has_command() && task.depends_on.empty() && task.depends_on_content.empty() &&
            task.inputs.empty() && task.outputs.empty() && !task.cache && task.args.empty() &&
            task.env.empty() && task.env_inputs.empty() && task.toolchain.empty() &&
            task.toolchain_refs.empty() && task.external_inputs.empty() && task.cwd.empty() &&
            task.resources.cpu == 1 && task.resources.memory_mb == 0 &&
            task.resources.named.empty() && task.exclusive_resources.empty()) {
            return run_legacy_fast_path(root, task, options.forwarded);
        }
    }

    const Clock::time_point graph_start = Clock::now();
    GraphResult graph = build_graph(config, resolved_roots, options.forwarded);
    graph_ms = elapsed_ms(graph_start);
    if (!graph.ok) {
        console::error(graph.error);
        if (graph.error.rfind("unknown task '", 0) == 0) {
            if (!config.tasks.empty()) {
                std::cerr << "  available tasks:";
                for (const auto& entry : config.tasks) std::cerr << " " << entry.first;
                std::cerr << "\n";
            } else {
                std::cerr << "  no tasks are configured in .nift/config.json\n";
            }
        }
        return 1;
    }

    std::string cache_root, namespace_id, cache_error;
    bool shared_cache = false;
    long long max_bytes = 0;
    if (!resolve_cache_settings(root, config, options, cache_root, shared_cache,
                                namespace_id, max_bytes, cache_error)) {
        console::error(cache_error);
        return 1;
    }
    CacheRuntime cache_runtime = build_cache_runtime(root, config, options, shared_cache,
                                                    namespace_id, cache_error);
    if (!cache_error.empty()) {
        console::error(cache_error);
        return 1;
    }
    Runner runner(root, config, options, resolve_self_executable(self_executable),
                  cache_root, shared_cache, namespace_id, max_bytes, cache_runtime);

    const int workers = options.workers > 0 ? options.workers
        : (config.task_workers > 0 ? config.task_workers
                                   : std::max(1, static_cast<int>(std::thread::hardware_concurrency())));
    const int cpu_budget = config.task_cpu_budget > 0 ? config.task_cpu_budget : workers;
    const long long memory_budget = config.task_memory_budget_mb;
    std::map<std::string, long long> named_capacity = config.resource_capacities;
    for (const auto& item : config.workspace_resource_capacities)
        named_capacity[item.first] = item.second;
    for (int i = 0; i < static_cast<int>(graph.nodes.size()); ++i) {
        const auto& def = *graph.nodes[static_cast<std::size_t>(i)].definition;
        for (const auto& item : def.resources.named) {
            const auto cap = named_capacity.find(item.first);
            if (cap == named_capacity.end()) {
                console::error("task '" + def.name + "' requests undeclared resource '" +
                               item.first + "'");
                return 1;
            }
            if (item.second > cap->second) {
                console::error("task '" + def.name + "' requests " + std::to_string(item.second) +
                               " of resource '" + item.first + "' but capacity is " +
                               std::to_string(cap->second));
                return 1;
            }
        }
        for (const auto& name : def.exclusive_resources) {
            const auto cap = named_capacity.find(name);
            if (cap != named_capacity.end() && cap->second < 1) {
                console::error("task '" + def.name + "' requires exclusive resource '" + name +
                               "' but its capacity is 0");
                return 1;
            }
        }
    }

    const int node_count = static_cast<int>(graph.nodes.size());
    struct Runtime {
        TaskReport report;
        std::string result_fp;
        std::string content_fp;
        int remaining = 0;
        int state = 0; // 0 pending, 1 ready, 2 running, 3 done
        bool success = false;
        bool dep_failed = false;
        Clock::time_point ready_time = Clock::now();
    };
    std::vector<Runtime> runtime(static_cast<std::size_t>(node_count));
    for (int i = 0; i < node_count; ++i) {
        const auto& node = graph.nodes[static_cast<std::size_t>(i)];
        runtime[static_cast<std::size_t>(i)].report.task = node.name;
        runtime[static_cast<std::size_t>(i)].report.cacheable = node.definition->cache;
        runtime[static_cast<std::size_t>(i)].remaining = static_cast<int>(node.deps.size());
        runtime[static_cast<std::size_t>(i)].report.dependencies = node.deps;
    }
    build_cancel::Scope cancel_scope;
    std::mutex mutex;
    std::condition_variable cv;
    std::deque<int> work_queue;
    std::deque<int> completion_queue;
    std::vector<int> ready_queue;
    int running = 0;
    int used_cpu = 0;
    long long used_memory = 0;
    std::map<std::string, long long> used_named;
    std::set<std::string> active_exclusive;
    int done_count = 0;
    bool stop_workers = false;
    bool cancelled_state = false;
    bool fail_fast_stop = false;
    int first_failure_exit = 0;

    const int thread_count = std::min(workers, std::max(1, node_count));
    std::vector<std::thread> threads;
    threads.reserve(static_cast<std::size_t>(thread_count));
    for (int t = 0; t < thread_count; ++t) {
        threads.emplace_back([&]() {
            for (;;) {
                int idx = -1;
                {
                    std::unique_lock<std::mutex> lock(mutex);
                    cv.wait(lock, [&] { return stop_workers || !work_queue.empty(); });
                    if (work_queue.empty()) {
                        if (stop_workers) return;
                        continue;
                    }
                    idx = work_queue.front();
                    work_queue.pop_front();
                }
                const GraphNode& node = graph.nodes[static_cast<std::size_t>(idx)];
                EvalResult result = runner.execute_node(
                    node, graph, runtime[static_cast<std::size_t>(idx)].report.queue_ms);
                {
                    std::lock_guard<std::mutex> lock(mutex);
                    runtime[static_cast<std::size_t>(idx)].report = std::move(result.report);
                    runtime[static_cast<std::size_t>(idx)].result_fp = std::move(result.result_fingerprint);
                    runtime[static_cast<std::size_t>(idx)].content_fp = std::move(result.content_fingerprint);
                    runtime[static_cast<std::size_t>(idx)].success = result.success;
                    completion_queue.push_back(idx);
                }
                cv.notify_all();
            }
        });
    }

    auto block_dependents = [&](int failed_idx, const std::string& failed_status) {
        std::deque<int> queue;
        const std::string failed_name = graph.nodes[static_cast<std::size_t>(failed_idx)].name;
        queue.push_back(failed_idx);
        std::set<int> visited;
        visited.insert(failed_idx);
        while (!queue.empty()) {
            const int parent_idx = queue.front();
            queue.pop_front();
            for (const auto& dep_name : graph.nodes[static_cast<std::size_t>(parent_idx)].dependents) {
                const int dep_idx = graph.index.at(dep_name);
                if (!visited.insert(dep_idx).second) continue;
                auto& rt = runtime[static_cast<std::size_t>(dep_idx)];
                if (rt.state == 3) continue;
                if (rt.state == 2) { queue.push_back(dep_idx); continue; }
                rt.state = 3;
                rt.dep_failed = true;
                rt.report = TaskReport{};
                rt.report.task = graph.nodes[static_cast<std::size_t>(dep_idx)].name;
                rt.report.cacheable = graph.nodes[static_cast<std::size_t>(dep_idx)].definition->cache;
                rt.report.dependencies = graph.nodes[static_cast<std::size_t>(dep_idx)].deps;
                rt.report.status = failed_status == "cancelled" ? "cancelled" : "blocked";
                rt.report.action = "skip";
                rt.report.error = failed_status == "cancelled"
                    ? "cancelled"
                    : "skipped because prerequisite '" + failed_name + "' failed";
                rt.report.reasons.push_back(Reason{
                    failed_status == "cancelled" ? "cancelled" : "dependency-failed",
                    {}, failed_name, {}});
                rt.report.exit_code = failed_status == "cancelled"
                    ? build_cancel::exit_code() : 1;
                rt.success = false;
                ++done_count;
                queue.push_back(dep_idx);
            }
        }
    };

    {
        std::lock_guard<std::mutex> lock(mutex);
        for (int i = 0; i < node_count; ++i) {
            if (runtime[static_cast<std::size_t>(i)].remaining == 0) {
                runtime[static_cast<std::size_t>(i)].state = 1;
                runtime[static_cast<std::size_t>(i)].ready_time = Clock::now();
                ready_queue.push_back(i);
            }
        }
    }

    const Clock::time_point run_start = Clock::now();
    auto fill_remaining = [&](bool cancelled) {
        for (int i = 0; i < node_count; ++i) {
            auto& rt = runtime[static_cast<std::size_t>(i)];
            if (rt.state == 3) continue;
            if (rt.state == 2) continue;
            rt.state = 3;
            rt.report = TaskReport{};
            rt.report.task = graph.nodes[static_cast<std::size_t>(i)].name;
            rt.report.cacheable = graph.nodes[static_cast<std::size_t>(i)].definition->cache;
            rt.report.dependencies = graph.nodes[static_cast<std::size_t>(i)].deps;
            rt.report.status = cancelled ? "cancelled" : (fail_fast_stop ? "skipped" : "blocked");
            rt.report.action = "skip";
            rt.report.error = cancelled ? "cancelled"
                : (fail_fast_stop ? "not started after task failure" : "unresolved dependencies");
            rt.report.reasons.push_back(Reason{
                cancelled ? "cancelled" : (fail_fast_stop ? "fail-fast" : "unresolved-dependencies"),
                {}, {}, {}});
            rt.report.exit_code = cancelled ? build_cancel::exit_code() : 1;
            rt.success = false;
            ++done_count;
        }
    };

    for (;;) {
        std::unique_lock<std::mutex> lock(mutex);
        while (!completion_queue.empty()) {
            const int idx = completion_queue.front();
            completion_queue.pop_front();
            auto& rt = runtime[static_cast<std::size_t>(idx)];
            const auto& def = *graph.nodes[static_cast<std::size_t>(idx)].definition;
            rt.state = 3;
            rt.report.finished_ms = elapsed_ms(run_start);
            --running;
            used_cpu -= def.resources.cpu;
            used_memory -= def.resources.memory_mb;
            for (const auto& item : def.resources.named) {
                auto found = used_named.find(item.first);
                if (found != used_named.end()) found->second -= item.second;
            }
            for (const auto& name : def.exclusive_resources) active_exclusive.erase(name);
            ++done_count;
            if (rt.success) {
                runner.set_result_fingerprint(rt.report.task, rt.result_fp);
                runner.set_content_fingerprint(rt.report.task, rt.content_fp);
                for (const auto& dep_name : graph.nodes[static_cast<std::size_t>(idx)].dependents) {
                    const int dep_idx = graph.index.at(dep_name);
                    auto& dep = runtime[static_cast<std::size_t>(dep_idx)];
                    if (dep.remaining > 0) --dep.remaining;
                    if (dep.remaining == 0 && !dep.dep_failed && dep.state == 0) {
                        dep.state = 1;
                        dep.ready_time = Clock::now();
                        ready_queue.push_back(dep_idx);
                    }
                }
            } else if (rt.report.status == "cancelled") {
                cancelled_state = true;
                block_dependents(idx, "cancelled");
            } else {
                if (rt.report.exit_code > 0 && first_failure_exit == 0)
                    first_failure_exit = rt.report.exit_code;
                if (options.fail_fast) fail_fast_stop = true;
                block_dependents(idx, rt.report.status);
            }
        }
        if (build_cancel::requested()) cancelled_state = true;

        if (!cancelled_state && !fail_fast_stop) {
            for (auto it = ready_queue.begin(); it != ready_queue.end();) {
                const int idx = *it;
                auto& rt = runtime[static_cast<std::size_t>(idx)];
                if (rt.state != 1) { it = ready_queue.erase(it); continue; }
                if (running >= workers) break;
                const auto& def = *graph.nodes[static_cast<std::size_t>(idx)].definition;
                const int cpu = def.resources.cpu;
                const long long memory = def.resources.memory_mb;
                const bool cpu_ok = used_cpu + cpu <= cpu_budget || running == 0;
                const bool memory_ok = memory_budget <= 0 ||
                                       used_memory + memory <= memory_budget || running == 0;
                if (!cpu_ok || !memory_ok) break;
                bool named_ok = true;
                for (const auto& name : def.exclusive_resources) {
                    const auto cap = named_capacity.find(name);
                    const long long capacity = cap == named_capacity.end() ? 1 : cap->second;
                    if (capacity < 1 || active_exclusive.count(name) ||
                        (used_named[name] > 0)) {
                        named_ok = false;
                        break;
                    }
                }
                if (named_ok) {
                    for (const auto& item : def.resources.named) {
                        if (active_exclusive.count(item.first)) { named_ok = false; break; }
                        const auto cap = named_capacity.find(item.first);
                        const long long capacity = cap == named_capacity.end() ? 0 : cap->second;
                        if (used_named[item.first] + item.second > capacity) {
                            named_ok = false;
                            break;
                        }
                    }
                }
                if (!named_ok) break;
                rt.state = 2;
                rt.report.queue_ms = elapsed_ms(rt.ready_time);
                rt.report.started_ms = elapsed_ms(run_start);
                ++running;
                used_cpu += cpu;
                used_memory += memory;
                for (const auto& item : def.resources.named)
                    used_named[item.first] += item.second;
                for (const auto& name : def.exclusive_resources)
                    active_exclusive.insert(name);
                work_queue.push_back(idx);
                it = ready_queue.erase(it);
                if (running >= workers) break;
            }
            // Work may have been queued after workers entered their wait;
            // wake them even when the ready queue is empty on this pass.
            cv.notify_all();
        }
        if (done_count >= node_count) break;
        if (running == 0) {
            if (cancelled_state || fail_fast_stop) {
                fill_remaining(cancelled_state);
                if (done_count >= node_count) break;
            } else {
                bool any_ready = false;
                for (int i = 0; i < node_count; ++i) {
                    auto& rt = runtime[static_cast<std::size_t>(i)];
                    if (rt.state == 0 && rt.remaining == 0 && !rt.dep_failed) {
                        rt.state = 1;
                        rt.ready_time = Clock::now();
                        ready_queue.push_back(i);
                        any_ready = true;
                    }
                }
                if (!any_ready) {
                    fill_remaining(false);
                    if (done_count >= node_count) break;
                }
                continue;
            }
        }
        cv.wait_for(lock, std::chrono::milliseconds(10));
    }

    {
        std::lock_guard<std::mutex> lock(mutex);
        stop_workers = true;
        work_queue.clear();
    }
    cv.notify_all();
    for (auto& thread : threads) if (thread.joinable()) thread.join();

    std::vector<TaskReport> reports;
    reports.reserve(graph.topo_order.size());
    for (int idx : graph.topo_order)
        reports.push_back(runtime[static_cast<std::size_t>(idx)].report);
    bool all_success = true;
    for (const auto& report : reports) if (!report.success) { all_success = false; break; }
    if (max_bytes > 0 && !options.dry_run && all_success && !cancelled_state) {
        std::error_code cache_ec;
        if (fs::exists(runner.cache().root(), cache_ec)) {
            std::string prune_error;
            const auto prune_result = runner.cache().prune(
                max_bytes, false, prune_error,
                [] { return build_cancel::active() && build_cancel::requested(); });
            if (!prune_error.empty()) {
                if (prune_error == "cancelled") cancelled_state = true;
                else runner.diagnostic("automatic task cache prune failed: " + prune_error);
            }
            for (const auto& warning : prune_result.warnings)
                runner.diagnostic("task cache prune: " + warning);
        }
    }
    int exit_code = all_success ? 0 : (first_failure_exit > 0 ? first_failure_exit : 1);
    if (cancelled_state) exit_code = build_cancel::exit_code();
    const long long total_ms = elapsed_ms(run_start);

    auto append_remote_stats = [&](json::Document& doc) {
        if (!runner.remote_active()) return;
        const auto stats = runner.remote_stats();
        json::Document remote = json::Document::make_object();
        remote["namespace"] = runner.remote_namespace();
        remote["manifest_hits"] = static_cast<double>(stats.manifest_hits);
        remote["objects_downloaded"] = static_cast<double>(stats.objects_downloaded);
        remote["objects_uploaded"] = static_cast<double>(stats.objects_uploaded);
        remote["bytes_downloaded"] = static_cast<double>(stats.bytes_downloaded);
        remote["bytes_uploaded"] = static_cast<double>(stats.bytes_uploaded);
        remote["errors"] = static_cast<double>(stats.errors);
        remote["conflicts"] = static_cast<double>(stats.conflicts);
        doc["remote_cache"] = remote;
    };
    if (options.json) {
        if (reports.size() == 1) {
            json::Document single = report_to_json(reports.front());
            append_remote_stats(single);
            const auto diagnostics = runner.diagnostics();
            if (!diagnostics.empty()) {
                json::Document diag = json::Document::make_array();
                for (const auto& item : diagnostics) diag.push_back(item);
                single["diagnostics"] = diag;
            }
            std::cout << single.dump(2) << "\n";
        } else {
            json::Document d = json::Document::make_object();
            d["schema_version"] = 2;
            json::Document tasks = json::Document::make_array();
            for (const auto& report : reports) tasks.push_back(report_to_json(report));
            d["status"] = cancelled_state ? "cancelled" : (all_success ? "ok" : "failed");
            d["exit_code"] = exit_code;
            d["duration_ms"] = static_cast<double>(total_ms);
            append_remote_stats(d);
            std::map<std::string, long long> finish_ms;
            long long critical = 0;
            for (const auto& report : reports) {
                long long start = 0;
                for (const auto& dep : report.dependencies) {
                    const auto found = finish_ms.find(dep);
                    if (found != finish_ms.end() && found->second > start) start = found->second;
                }
                const long long finish = start + std::max(0LL, report.duration_ms);
                finish_ms[report.task] = finish;
                if (finish > critical) critical = finish;
                for (const auto& dep : report.dependencies) (void)dep;
            }
            d["critical_path_ms"] = static_cast<double>(critical);
            d["tasks"] = tasks;
            const auto diagnostics = runner.diagnostics();
            if (!diagnostics.empty()) {
                json::Document diag = json::Document::make_array();
                for (const auto& item : diagnostics) diag.push_back(item);
                d["diagnostics"] = diag;
            }
            std::cout << d.dump(2) << "\n";
        }
    } else {
        for (const auto& report : reports) {
            if (options.explain) print_explanation(report);
            else if (!report.success && !report.error.empty() && report.status == "blocked")
                std::cerr << console::dim("nift: " + report.error) << "\n";
        }
        for (const auto& report : reports) {
            if (report.status == "failed" || report.status == "cancelled") {
                if (!report.error.empty()) console::error(report.error);
            }
        }
    }
    if (options.profile) {
        auto build_profile = [&]() {
            json::Document profile = json::Document::make_object();
            profile["schema_version"] = 1;
            profile["profile_kind"] = "nift-task-profile";
            profile["total_ms"] = static_cast<double>(elapsed_ms(command_start));
            profile["scheduling_ms"] = static_cast<double>(total_ms);
            json::Document phases = json::Document::make_object();
            phases["config_ms"] = static_cast<double>(config_ms);
            phases["workspace_ms"] = static_cast<double>(workspace_ms);
            phases["graph_ms"] = static_cast<double>(graph_ms);
            phases["scheduling_ms"] = static_cast<double>(total_ms);
            long long toolchain = 0, inputs = 0, hashing = 0, collect = 0, lookup = 0,
                      restore = 0, execute = 0, publish = 0, remote_lookup = 0,
                      remote_publish = 0, queue = 0;
            json::Document tasks = json::Document::make_array();
            for (const auto& report : reports) {
                toolchain += report.toolchain_ms;
                inputs += report.input_ms;
                hashing += report.hashing_ms;
                collect += report.collect_ms;
                lookup += report.cache_lookup_ms;
                restore += report.restore_ms;
                execute += report.execute_ms;
                publish += report.publish_ms;
                remote_lookup += report.remote_lookup_ms;
                remote_publish += report.remote_publish_ms;
                queue += report.queue_ms;
                tasks.push_back(report_to_json(report));
            }
            phases["queue_ms"] = static_cast<double>(queue);
            phases["toolchain_ms"] = static_cast<double>(toolchain);
            phases["input_ms"] = static_cast<double>(inputs);
            phases["hashing_ms"] = static_cast<double>(hashing);
            phases["collect_ms"] = static_cast<double>(collect);
            phases["cache_lookup_ms"] = static_cast<double>(lookup);
            phases["restore_ms"] = static_cast<double>(restore);
            phases["execute_ms"] = static_cast<double>(execute);
            phases["publish_ms"] = static_cast<double>(publish);
            phases["remote_lookup_ms"] = static_cast<double>(remote_lookup);
            phases["remote_publish_ms"] = static_cast<double>(remote_publish);
            profile["phases"] = phases;
            if (runner.remote_active()) {
                const auto stats = runner.remote_stats();
                json::Document remote = json::Document::make_object();
                remote["namespace"] = runner.remote_namespace();
                remote["manifest_hits"] = static_cast<double>(stats.manifest_hits);
                remote["objects_downloaded"] = static_cast<double>(stats.objects_downloaded);
                remote["objects_uploaded"] = static_cast<double>(stats.objects_uploaded);
                remote["bytes_downloaded"] = static_cast<double>(stats.bytes_downloaded);
                remote["bytes_uploaded"] = static_cast<double>(stats.bytes_uploaded);
                remote["errors"] = static_cast<double>(stats.errors);
                remote["conflicts"] = static_cast<double>(stats.conflicts);
                profile["remote_cache"] = remote;
            }
            profile["tasks"] = tasks;
            return profile;
        };
        const fs::path profile_path = options.profile_path.empty()
            ? (root / ".nift" / "tasks" / "profile.json")
            : (fs::path(options.profile_path).is_absolute()
                   ? fs::path(options.profile_path)
                   : root / options.profile_path);
        const json::Document profile = build_profile();
        std::error_code profile_ec;
        if (!profile_path.parent_path().empty())
            fs::create_directories(profile_path.parent_path(), profile_ec);
        if (!filesystem::write_file(profile_path.string(), profile.dump(2) + "\n"))
            console::error("cannot write profile to " + profile_path.generic_string());
        if (!options.trace_path.empty()) {
            const fs::path trace_path = fs::path(options.trace_path).is_absolute()
                ? fs::path(options.trace_path) : root / options.trace_path;
            json::Document trace = json::Document::make_object();
            trace["displayTimeUnit"] = "ms";
            json::Document events = json::Document::make_array();
            auto add_event = [&](const std::string& name, const std::string& category,
                                 long long ts_ms, long long dur_ms, int tid,
                                 const std::string& task_name = {}) {
                if (dur_ms < 0) dur_ms = 0;
                json::Document event = json::Document::make_object();
                event["name"] = name;
                event["cat"] = category;
                event["ph"] = "X";
                event["pid"] = 1;
                event["tid"] = tid;
                event["ts"] = static_cast<double>(ts_ms) * 1000.0;
                event["dur"] = static_cast<double>(dur_ms) * 1000.0;
                if (!task_name.empty()) {
                    json::Document args = json::Document::make_object();
                    args["task"] = task_name;
                    event["args"] = args;
                }
                events.push_back(event);
            };
            long long cursor = 0;
            add_event("config", "runner", 0, config_ms, 0);
            cursor += config_ms;
            add_event("workspace", "runner", cursor, workspace_ms, 0);
            cursor += workspace_ms;
            add_event("graph", "runner", cursor, graph_ms, 0);
            cursor += graph_ms;
            for (const auto& report : reports) {
                const long long base = report.started_ms;
                long long offset = base;
                add_event("queue", "task", std::max(0LL, base - report.queue_ms),
                          report.queue_ms, 1, report.task);
                add_event("hashing", "task", offset, report.hashing_ms, 1, report.task);
                offset += report.hashing_ms;
                add_event("cache_lookup", "task", offset, report.cache_lookup_ms, 1, report.task);
                offset += report.cache_lookup_ms;
                add_event("restore", "task", offset, report.restore_ms, 1, report.task);
                offset += report.restore_ms;
                add_event("execute", "task", offset, report.execute_ms, 1, report.task);
                offset += report.execute_ms;
                add_event("publish", "task", offset, report.publish_ms, 1, report.task);
            }
            trace["traceEvents"] = events;
            std::error_code trace_ec;
            if (!trace_path.parent_path().empty())
                fs::create_directories(trace_path.parent_path(), trace_ec);
            if (!filesystem::write_file(trace_path.string(), trace.dump(2) + "\n"))
                console::error("cannot write trace to " + trace_path.generic_string());
        }
        if (options.json && options.profile_path.empty() && options.trace_path.empty()) {
            // The profile document is available at the default path; per-task
            // phase fields are already present in the run JSON itself.
        }
    }
    if (runner.remote_active()) {
        const auto stats = runner.remote_stats();
        const bool any_activity = stats.manifest_hits || stats.objects_downloaded ||
            stats.objects_uploaded || stats.bytes_downloaded || stats.bytes_uploaded ||
            stats.errors || stats.conflicts;
        if (any_activity) {
            long long transfer_ms = 0;
            for (const auto& report : reports)
                transfer_ms += report.remote_lookup_ms + report.remote_publish_ms;
            const fs::path stats_path = root / ".nift" / "tasks" / "remote-stats.json";
            const fs::path lock_path = root / ".nift" / "tasks" / "remote-stats.lock";
            FileLock lock;
            std::string lock_error;
            if (lock.try_lock(lock_path, LockMode::Exclusive, lock_error)) {
                json::Document existing = json::Document::make_object();
                std::string load_error;
                if (load_json_file(stats_path, existing, load_error) && existing.is_object()) {
                    // keep existing counters
                } else {
                    existing = json::Document::make_object();
                }
                auto add_counter = [&](const char* key, double increment) {
                    double value = 0;
                    if (existing.has(key) && existing[key].is_number()) value = existing[key].num;
                    existing[key] = value + increment;
                };
                add_counter("schema", 1);
                if (!existing.has("schema")) existing["schema"] = 1;
                add_counter("manifest_hits", static_cast<double>(stats.manifest_hits));
                add_counter("objects_downloaded", static_cast<double>(stats.objects_downloaded));
                add_counter("objects_uploaded", static_cast<double>(stats.objects_uploaded));
                add_counter("bytes_downloaded", static_cast<double>(stats.bytes_downloaded));
                add_counter("bytes_uploaded", static_cast<double>(stats.bytes_uploaded));
                add_counter("errors", static_cast<double>(stats.errors));
                add_counter("conflicts", static_cast<double>(stats.conflicts));
                add_counter("transfer_ms", static_cast<double>(transfer_ms));
                existing["last_used_unix"] = static_cast<double>(unix_seconds());
                // schema is a version marker, not a counter.
                existing["schema"] = 1;
                std::error_code dir_ec;
                fs::create_directories(stats_path.parent_path(), dir_ec);
                save_json_file(stats_path, existing);
                lock.unlock();
            }
        }
    }
    return exit_code;
}

int run_cache_command(int argc, char** argv) {
    build_cancel::Scope cancel_scope;
    const auto cancelled = [] { return build_cancel::active() && build_cancel::requested(); };
    std::string subcommand;
    RunOptions options;
    bool all_namespaces = false;
    bool max_bytes_set = false;
    long long max_bytes_override = 0;
    for (int i = 2; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--json") { options.json = true; continue; }
        if (arg.rfind("--cache=", 0) == 0) {
            options.cache_policy = arg.substr(8);
            if (options.cache_policy.empty()) {
                console::error("--cache requires a policy such as local:rw,remote:r");
                return 1;
            }
            continue;
        }
        if (arg == "--all-namespaces") { all_namespaces = true; continue; }
        if (arg.rfind("--cache-dir=", 0) == 0) {
            options.cache_dir_override = arg.substr(12);
            if (options.cache_dir_override.empty()) {
                console::error("--cache-dir requires a path");
                return 1;
            }
            continue;
        }
        if (arg == "--cache-dir") {
            if (i + 1 >= argc) { console::error("--cache-dir requires a path"); return 1; }
            options.cache_dir_override = argv[++i];
            continue;
        }
        if (arg.rfind("--max-bytes=", 0) == 0) {
            if (!parse_nonnegative_long(arg.substr(12), max_bytes_override)) {
                console::error("--max-bytes must be a non-negative integer");
                return 1;
            }
            max_bytes_set = true;
            continue;
        }
        if (arg == "--max-bytes") {
            if (i + 1 >= argc || !parse_nonnegative_long(argv[i + 1], max_bytes_override)) {
                console::error("--max-bytes must be a non-negative integer");
                return 1;
            }
            ++i;
            max_bytes_set = true;
            continue;
        }
        if (!arg.empty() && arg[0] == '-') {
            console::error("unknown cache option '" + arg + "'");
            return 1;
        }
        if (!subcommand.empty()) {
            console::error("unexpected cache argument '" + arg + "'");
            return 1;
        }
        subcommand = arg;
    }
    if (subcommand.empty()) subcommand = "status";
    if (subcommand != "status" && subcommand != "verify" &&
        subcommand != "prune" && subcommand != "clean") {
        console::error("unknown cache command '" + subcommand +
                       "' (expected status, verify, prune or clean)");
        return 1;
    }
    fs::path root = find_project_root(false);
    Config config;
    std::string config_error;
    if (!root.empty()) {
        if (!project_read::load_config(root, config, config_error)) {
            console::error(config_error);
            return 1;
        }
    } else if (!options.cache_dir_override.empty()) {
        root = fs::absolute(fs::current_path());
    } else {
        console::error("not a Nift project (no .nift/config.json found from " +
                       fs::current_path().generic_string() + ")");
        return 1;
    }
    std::string cache_root, namespace_id, error;
    bool shared = false;
    long long max_bytes = 0;
    if (!resolve_cache_settings(root, config, options, cache_root, shared,
                                namespace_id, max_bytes, error)) {
        console::error(error);
        return 1;
    }
    TaskCache cache(cache_root, shared, namespace_id, max_bytes);

    if (subcommand == "status") {
        const auto stats = cache.stats(error);
        if (!error.empty()) { console::error(error); return 1; }
        CacheRuntime runtime = build_cache_runtime(root, config, options, shared,
                                                   namespace_id, error);
        if (!error.empty()) { console::error(error); return 1; }
        json::Document remote_stats;
        bool has_remote_stats = false;
        if (runtime.remote.configured) {
            std::string stats_error;
            if (load_json_file(root / ".nift" / "tasks" / "remote-stats.json",
                               remote_stats, stats_error) &&
                remote_stats.is_object()) {
                has_remote_stats = true;
            }
        }
        if (options.json) {
            json::Document d = json::Document::make_object();
            d["cache_dir"] = cache_root;
            d["namespace"] = namespace_id;
            d["shared"] = shared;
            d["entries"] = static_cast<double>(stats.entries);
            d["objects"] = static_cast<double>(stats.objects);
            d["object_bytes"] = static_cast<double>(stats.object_bytes);
            d["entry_bytes"] = static_cast<double>(stats.entry_bytes);
            d["max_bytes"] = static_cast<double>(max_bytes);
            d["local_cache"] = json::Document::make_object();
            d["local_cache"]["read"] = runtime.local_read;
            d["local_cache"]["write"] = runtime.local_write;
            d["local_cache"]["source"] = shared ? "shared-local" : "project-local";
            d["remote_cache"] = json::Document::make_object();
            d["remote_cache"]["configured"] = runtime.remote.configured;
            d["remote_cache"]["url"] = runtime.remote.base_url;
            d["remote_cache"]["namespace"] = runtime.remote.namespace_id;
            d["remote_cache"]["read"] = runtime.remote.read_enabled;
            d["remote_cache"]["write"] = runtime.remote.write_enabled;
            d["remote_cache"]["strict"] = runtime.remote.strict;
            d["remote_cache"]["sig_required"] = runtime.remote.sign_required;
            if (has_remote_stats) d["remote_stats"] = remote_stats;
            std::cout << d.dump(2) << "\n";
        } else {
            std::cout << console::heading("Nift task cache") << "\n\n";
            std::cout << "  directory: " << cache_root << "\n";
            std::cout << "  namespace: " << namespace_id << "\n";
            std::cout << "  mode: " << (shared ? "shared-local" : "project-local") << "\n";
            std::cout << "  entries: " << stats.entries << "\n";
            std::cout << "  objects: " << stats.objects << "\n";
            std::cout << "  size: " << (stats.object_bytes + stats.entry_bytes) << " bytes\n";
            if (max_bytes > 0) std::cout << "  limit: " << max_bytes << " bytes\n";
            else std::cout << "  limit: unlimited\n";
            if (runtime.remote.configured) {
                std::cout << "  remote: " << runtime.remote.base_url << "\n";
                std::cout << "  remote namespace: " << runtime.remote.namespace_id << "\n";
                std::cout << "  remote policy: "
                          << (runtime.remote.read_enabled ? "read" : "")
                          << (runtime.remote.read_enabled && runtime.remote.write_enabled ? "+" : "")
                          << (runtime.remote.write_enabled ? "write" : "off") << "\n";
                std::cout << "  remote strict: "
                          << (runtime.remote.strict ? "yes" : "no") << "\n";
                if (has_remote_stats) {
                    auto number = [&](const char* key) -> double {
                        return remote_stats.has(key) && remote_stats[key].is_number()
                            ? remote_stats[key].num : 0;
                    };
                    std::cout << "  remote hits: " << number("manifest_hits") << "\n";
                    std::cout << "  remote downloaded: " << number("bytes_downloaded") << " bytes\n";
                    std::cout << "  remote uploaded: " << number("bytes_uploaded") << " bytes\n";
                }
            } else {
                std::cout << "  remote: disabled\n";
            }
        }
        return 0;
    }
    if (subcommand == "verify") {
        const auto result = cache.verify(true, all_namespaces, cancelled);
        if (options.json) {
            json::Document d = json::Document::make_object();
            d["ok"] = result.ok;
            d["checked_entries"] = static_cast<double>(result.checked_entries);
            d["checked_objects"] = static_cast<double>(result.checked_objects);
            json::Document problems = json::Document::make_array();
            for (const auto& item : result.problems) problems.push_back(item);
            d["problems"] = problems;
            std::cout << d.dump(2) << "\n";
        } else {
            std::cout << "checked " << result.checked_entries << " cache entries and "
                      << result.checked_objects << " artifacts: "
                      << (result.ok ? "ok" : "corrupt") << "\n";
            for (const auto& item : result.problems) std::cerr << console::dim("  " + item) << "\n";
        }
        return result.ok ? 0 : 1;
    }
    if (subcommand == "prune") {
        const long long limit = max_bytes_set ? max_bytes_override : -1;
        const auto result = cache.prune(limit, all_namespaces, error, cancelled);
        if (!error.empty()) { console::error(error); return 1; }
        if (options.json) {
            json::Document d = json::Document::make_object();
            d["removed_entries"] = static_cast<double>(result.removed_entries);
            d["removed_objects"] = static_cast<double>(result.removed_objects);
            d["freed_bytes"] = static_cast<double>(result.freed_bytes);
            json::Document warnings = json::Document::make_array();
            for (const auto& item : result.warnings) warnings.push_back(item);
            d["warnings"] = warnings;
            std::cout << d.dump(2) << "\n";
        } else {
            std::cout << "pruned " << result.removed_entries << " entries and "
                      << result.removed_objects << " unreferenced artifacts ("
                      << result.freed_bytes << " bytes freed)\n";
            for (const auto& item : result.warnings) std::cerr << console::dim("  " + item) << "\n";
        }
        return 0;
    }
    if (subcommand == "clean") {
        if (!cache.clean(all_namespaces, error, cancelled)) { console::error(error); return 1; }
        if (options.json) {
            json::Document d = json::Document::make_object();
            d["cleaned"] = true;
            d["cache_dir"] = cache_root;
            std::cout << d.dump(2) << "\n";
        } else {
            std::cout << "cleaned task cache entries in " << cache_root << "\n";
        }
        return 0;
    }
    return 0;
}

bool ensure_gitignore_line(const std::string& line) {
    const auto existing = filesystem::read_file_checked(".gitignore");
    if (existing) {
        std::istringstream stream(*existing);
        std::string item;
        while (std::getline(stream, item)) {
            while (!item.empty() && (item.back() == '\r' || item.back() == ' ')) item.pop_back();
            if (item == line) return true;
        }
        std::string updated = *existing;
        if (!updated.empty() && updated.back() != '\n') updated.push_back('\n');
        updated += line + "\n";
        return filesystem::write_file(".gitignore", updated);
    }
    return filesystem::write_file(".gitignore", line + "\n");
}

} // namespace

bool handles_task_command(const std::string& command) {
    return command == "tasks" || command == "cache";
}

int run_task_command(int argc, char** argv, const char* self_executable) {
    if (argc > 1 && std::string(argv[1]) == "tasks")
        return run_tasks_command(argc, argv, self_executable);
    if (argc > 1 && std::string(argv[1]) == "cache")
        return run_cache_command(argc, argv);
    return 1;
}

int run_named_task_cli(int argc, char** argv, const char* self_executable) {
    return run_tasks_command(argc, argv, self_executable);
}

void print_task_help_entries() {
    auto row = [](const std::string& command, const std::string& usage,
                  const std::string& description) {
        std::cout << "  " << console::good(command);
        if (!usage.empty()) std::cout << ' ' << usage;
        const std::size_t visible = 2 + command.size() + (usage.empty() ? 0 : 1 + usage.size());
        std::cout << std::string(visible < 37 ? 37 - visible : 2, ' ')
                  << console::dim(description) << '\n';
    };
    std::cout << '\n' << console::dim("Tasks") << '\n';
    row("tasks", "[--json] [--graph]", "List configured tasks and their dependencies");
    row("cache", "status|verify|prune|clean", "Inspect or maintain the task result cache");
    row("run", "<task> [tasks...] [options]", "Run dependency-aware tasks with optional result caching");
}

bool initialise_tasks_only_project() {
    if (filesystem::path_exists(".nift/config.json")) {
        console::error("cannot initialise task-only project: .nift/config.json already exists");
        return false;
    }
    std::error_code ec;
    fs::create_directories(".nift", ec);
    if (ec) {
        console::error("cannot create .nift directory: " + ec.message());
        return false;
    }
    std::string lock_error;
    if (!ProjectOwnership::ensure_lock_file(".nift", &lock_error)) {
        console::error("cannot initialise project: " + lock_error);
        return false;
    }
    json::Document config = json::Document::make_object();
    config["tasks"] = json::Document::make_object();
    if (!save_json_file(".nift/config.json", config)) {
        console::error("cannot write .nift/config.json");
        return false;
    }
    if (!ensure_gitignore_line(".nift/.lock") ||
        !ensure_gitignore_line(".nift/task-cache/") ||
        !ensure_gitignore_line(".nift/tasks/")) {
        console::error("cannot update .gitignore");
        return false;
    }
    std::cout << console::good("✓") << " Initialised task-only Nift project\n";
    std::cout << console::dim("  edit .nift/config.json to declare tasks, then run 'nift run <task>'") << "\n";
    return true;
}

} // namespace nift::tasks
