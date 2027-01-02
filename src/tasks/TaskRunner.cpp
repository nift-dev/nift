#include "Json.h"
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC optimize("Os")
#endif
#include "TaskRunner.h"
#include "TaskCache.h"
#include "TaskFiles.h"
#include "TaskModel.h"
#include "TaskWorkspace.h"
#include "TaskRemote.h"
#include "TaskDistributed.h"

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
#include <unordered_set>

#ifndef _WIN32
extern char** environ;
#include <limits.h>
#include <unistd.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/wait.h>
#include <sys/stat.h>
#ifdef __linux__
#include <poll.h>
#include <sys/inotify.h>
#endif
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
    bool persistent = false;
    int attempts = 1;
    std::string distributed_worker;
    long long service_pid = 0;
    std::string service_log;
    long long readiness_ms = 0;
    std::vector<std::string> undeclared_inputs;
    std::vector<std::string> undeclared_outputs;
    std::vector<std::string> suggested_inputs;
    std::vector<std::string> observed_inputs;
    std::vector<std::string> observed_outputs;
    std::vector<std::string> dependencies;
    std::vector<Reason> reasons;
};

struct EvalResult {
    TaskReport report;
    std::string result_fingerprint;
    std::string content_fingerprint;
    bool success = false;
};

struct InputSnapshot {
    std::map<std::string, InputEntry> entries;
    std::string key_bytes;
    std::string key_digest;
    std::uint64_t hashed_bytes = 0;
};

using InputSnapshotPtr = std::shared_ptr<const InputSnapshot>;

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
    std::map<std::string, std::string> lockfile_hashes;
    std::map<std::string, std::string> dependencies;
    std::map<std::string, std::string> content_dependencies;
    InputSnapshotPtr input_snapshot;
    std::map<std::string, InputEntry> observed_inputs;
    std::uint64_t hashed_bytes = 0;
};

const std::map<std::string, InputEntry>& fingerprint_inputs(const Fingerprint& fp) {
    static const std::map<std::string, InputEntry> empty;
    return fp.input_snapshot ? fp.input_snapshot->entries : empty;
}

void append_key_field(std::string& out, const std::string& value) {
    std::uint64_t size = value.size();
    for (int i = 0; i < 8; ++i) out.push_back(static_cast<char>((size >> (i * 8)) & 0xffu));
    out.append(value);
}

void append_key_u64(std::string& out, std::uint64_t value) {
    for (int i = 0; i < 8; ++i) out.push_back(static_cast<char>((value >> (i * 8)) & 0xffu));
}

std::string encoded_component(const std::string& value) {
    return std::to_string(value.size()) + ":" + value;
}

std::string make_cache_key(std::initializer_list<std::string> parts) {
    std::string key;
    for (const auto& part : parts) {
        key += std::to_string(part.size());
        key.push_back(':');
        key += part;
    }
    return key;
}

InputSnapshotPtr make_input_snapshot(std::map<std::string, InputEntry> entries) {
    auto snapshot = std::make_shared<InputSnapshot>();
    snapshot->entries = std::move(entries);
    for (const auto& item : snapshot->entries) {
        const auto& entry = item.second;
        append_key_field(snapshot->key_bytes, "inputPath");
        append_key_field(snapshot->key_bytes, item.first);
        append_key_field(snapshot->key_bytes, "inputType");
        append_key_field(snapshot->key_bytes, entry.type);
        append_key_field(snapshot->key_bytes, "inputMode");
        append_key_u64(snapshot->key_bytes, entry.mode);
        if (entry.type == "file") {
            append_key_field(snapshot->key_bytes, "inputSize");
            append_key_u64(snapshot->key_bytes, entry.size);
            append_key_field(snapshot->key_bytes, "inputSha");
            append_key_field(snapshot->key_bytes, entry.sha256);
            snapshot->hashed_bytes += entry.size;
        } else if (entry.type == "directory") {
            append_key_field(snapshot->key_bytes, "inputDirectory");
            append_key_field(snapshot->key_bytes, "1");
        } else {
            append_key_field(snapshot->key_bytes, "inputLink");
            append_key_field(snapshot->key_bytes, entry.link_target);
            append_key_field(snapshot->key_bytes, "inputSha");
            append_key_field(snapshot->key_bytes, entry.sha256);
        }
    }
    snapshot->key_digest = sha256_text(snapshot->key_bytes);
    return snapshot;
}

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
    std::string graph_html_path;
    long long watch_interval_ms = 300;
    long long watch_debounce_ms = 100;
    long long watch_max_runs = 0;
    bool audit_inputs = false;
    bool audit_outputs = false;
    bool infer_inputs = false;
    bool distributed = false;
    bool distributed_source = false;
    int shard_index = 0;
    int shard_total = 0;
    std::string coordinator_url;
    std::string coordinator_project;
    std::string coordinator_token_env;
    int distributed_timeout_seconds = 0;
    int distributed_poll_ms = 0;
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

fs::path find_task_root(Config& loaded_config, bool& config_loaded, std::string& error) {
    (void)error;
    config_loaded = false;
    std::error_code error_code;
    fs::path path = fs::absolute(fs::current_path(), error_code);
    if (error_code) return {};
    while (true) {
        const bool has_config = filesystem::path_exists(path / ".nift/config.json");
        const bool has_tracked = filesystem::path_exists(path / ".nift/tracked.json");
        if (has_config && has_tracked) return path;
        if (has_config) {
            Config candidate;
            std::string config_error;
            if (!project_read::load_config(path, candidate, config_error)) return path;
            if (candidate.tasks_only || !candidate.tasks.empty()) {
                loaded_config = std::move(candidate);
                config_loaded = true;
                return path;
            }
        }
        const fs::path parent = path.parent_path();
        if (parent == path) return {};
        path = parent;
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

std::vector<std::string> decode_task_stack_text(const std::string& text) {
    std::vector<std::string> entries;
    std::string previous_root;
    std::size_t start = 0;
    while (start <= text.size()) {
        const std::size_t end = text.find('\n', start);
        const std::string line = text.substr(start, end == std::string::npos ? std::string::npos : end - start);
        if (!line.empty()) {
            if (line[0] == '~' && !previous_root.empty()) {
                entries.push_back(previous_root + kTaskStackSeparator + line.substr(1));
            } else if (line[0] == '~') {
                entries.push_back(line.substr(1));
            } else {
                entries.push_back(line);
                const std::size_t separator = line.find(kTaskStackSeparator);
                if (separator != std::string::npos) previous_root = line.substr(0, separator);
            }
        }
        if (end == std::string::npos) break;
        start = end + 1;
    }
    return entries;
}

std::vector<std::string> task_stack() {
    const char* v2_count = std::getenv("NIFT_TASK_STACK_V2_COUNT");
    if (v2_count != nullptr) {
        char* end = nullptr;
        const long long count = std::strtoll(v2_count, &end, 10);
        if (end != v2_count && *end == '\0' && count > 0 && count <= 1024) {
            std::string combined;
            for (long long i = 0; i < count; ++i) {
                const std::string name = "NIFT_TASK_STACK_V2_" + std::to_string(i);
                if (const char* chunk = std::getenv(name.c_str())) combined += chunk;
            }
            return decode_task_stack_text(combined);
        }
    }
    const char* env = std::getenv("NIFT_TASK_STACK");
    if (env == nullptr || *env == '\0') return {};
    return decode_task_stack_text(std::string(env));
}

void set_task_stack_environment(std::map<std::string, std::string>& environment,
                                const std::vector<std::string>& entries) {
    std::string legacy;
    for (const auto& entry : entries) legacy += entry + "\n";
    // Preserve the historical single-variable encoding for normal depths.
    if (legacy.size() <= 60000 && legacy.size() <= 100000) {
        environment["NIFT_TASK_STACK"] = legacy;
        environment["NIFT_TASK_STACK_V2_COUNT"] = "0";
        return;
    }
    std::string compact;
    std::string previous_root;
    for (const auto& entry : entries) {
        const std::size_t separator = entry.find(kTaskStackSeparator);
        if (separator == std::string::npos) {
            compact += entry;
            compact.push_back('\n');
            continue;
        }
        const std::string root = entry.substr(0, separator);
        const std::string name = entry.substr(separator + 1);
        if (root == previous_root) {
            compact.push_back('~');
            compact += name;
        } else {
            compact += entry;
            previous_root = root;
        }
        compact.push_back('\n');
    }
    environment["NIFT_TASK_STACK"].clear();
    std::vector<std::string> chunks;
    constexpr std::size_t chunk_limit = 60000;
    std::size_t offset = 0;
    while (offset < compact.size()) {
        std::size_t end = std::min(compact.size(), offset + chunk_limit);
        if (end < compact.size()) {
            const std::size_t newline = compact.rfind('\n', end);
            if (newline != std::string::npos && newline >= offset) end = newline + 1;
        }
        chunks.push_back(compact.substr(offset, end - offset));
        offset = end;
    }
    environment["NIFT_TASK_STACK_V2_COUNT"] = std::to_string(chunks.size());
    for (std::size_t i = 0; i < chunks.size(); ++i)
        environment["NIFT_TASK_STACK_V2_" + std::to_string(i)] = std::move(chunks[i]);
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

fs::path observed_contract_path(const fs::path& root, const std::string& task_name) {
    return root / ".nift" / "tasks" / "observed" / (sha256_text(task_name) + ".json");
}

bool load_observed_contract(const fs::path& root, const std::string& task_name,
                            std::vector<std::string>& inputs,
                            std::vector<std::string>& outputs) {
    inputs.clear();
    outputs.clear();
    const fs::path path = observed_contract_path(root, task_name);
    json::Document document;
    std::string error;
    if (!load_json_file(path, document, error) || !document.is_object()) return false;
    if (!document.has("schema") || !document["schema"].is_number() ||
        static_cast<int>(document["schema"].num) != 1) return false;
    auto load_array = [&](const char* key, std::vector<std::string>& target) {
        if (!document.has(key) || !document[key].is_array()) return;
        for (const auto& item : document[key].array)
            if (item.is_string()) target.push_back(item.string);
    };
    load_array("observedInputs", inputs);
    load_array("observedOutputs", outputs);
    return true;
}

bool save_observed_contract(const fs::path& root, const std::string& task_name,
                            const std::vector<std::string>& inputs,
                            const std::vector<std::string>& outputs) {
    json::Document document = json::Document::make_object();
    document["schema"] = 1;
    document["task"] = task_name;
    json::Document input_array = json::Document::make_array();
    for (const auto& item : inputs) input_array.push_back(item);
    document["observedInputs"] = input_array;
    json::Document output_array = json::Document::make_array();
    for (const auto& item : outputs) output_array.push_back(item);
    document["observedOutputs"] = output_array;
    std::error_code ec;
    fs::create_directories(observed_contract_path(root, task_name).parent_path(), ec);
    return !ec && save_json_file(observed_contract_path(root, task_name), document);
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
    load_map("lockfileHashes", state.lockfile_hashes);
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
    auto load_string_array = [&](const char* key, std::vector<std::string>& target) {
        if (!d.has(key) || !d[key].is_array()) return;
        for (const auto& item : d[key].array)
            if (item.is_string()) target.push_back(item.string);
    };
    load_string_array("observedInputs", state.observed_inputs);
    load_string_array("observedOutputs", state.observed_outputs);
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
        obj.object.reserve(values.size());
        for (const auto& item : values) obj.object.emplace_back(item.first, item.second);
        d[key] = std::move(obj);
    };
    save_map("envHashes", state.env_hashes);
    save_map("envInputHashes", state.env_input_hashes);
    save_map("toolchainHashes", state.toolchain_hashes);
    save_map("externalHashes", state.external_hashes);
    save_map("lockfileHashes", state.lockfile_hashes);
    save_map("dependencies", state.dependencies);
    save_map("contentDependencies", state.content_dependencies);
    json::Document inputs = json::Document::make_object();
    inputs.object.reserve(state.inputs.size());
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
        inputs.object.emplace_back(item.first, std::move(value));
    }
    d["inputs"] = std::move(inputs);
    auto save_string_array = [&](const char* key, const std::vector<std::string>& values) {
        if (values.empty()) return;
        json::Document array = json::Document::make_array();
        array.array.reserve(values.size());
        for (const auto& item : values) array.push_back(item);
        d[key] = std::move(array);
    };
    save_string_array("observedInputs", state.observed_inputs);
    save_string_array("observedOutputs", state.observed_outputs);
    json::Document outputs = json::Document::make_array();
    outputs.array.reserve(state.outputs.size());
    for (const auto& entry : state.outputs) outputs.push_back(output_entry_to_json(entry, true));
    d["outputs"] = std::move(outputs);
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
        std::unordered_set<std::string> seen_deps;
        std::unordered_set<std::string> seen_content_deps;
        seen_deps.reserve(node.definition->depends_on.size() +
                          node.definition->depends_on_content.size() +
                          node.definition->services.size());
        seen_content_deps.reserve(node.definition->depends_on_content.size());
        auto add_dep = [&](const std::string& dep) {
            if (seen_deps.insert(dep).second) node.deps.push_back(dep);
        };
        for (const auto& dep : node.definition->depends_on) add_dep(dep);
        for (const auto& dep : node.definition->depends_on_content) {
            add_dep(dep);
            if (seen_content_deps.insert(dep).second)
                node.content_deps.push_back(dep);
        }
        for (const auto& service : node.definition->services) add_dep(service);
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
                    const auto& current_def = config.tasks.at(current_name);
                    const bool is_service = std::find(current_def.services.begin(),
                                                      current_def.services.end(), dep) !=
                                            current_def.services.end();
                    result.error = "task '" + current_name + "' " +
                        (is_service ? "references unknown service '" : "depends on unknown task '") +
                        dep + "'";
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
    for (const auto& node : result.nodes) {
        for (const auto& service : node.definition->services) {
            const auto target = config.tasks.find(service);
            if (target == config.tasks.end()) {
                result.error = "task '" + node.name + "' references unknown service '" + service + "'";
                return result;
            }
            if (!target->second.persistent) {
                result.error = "task '" + node.name + "' service '" + service +
                               "' is not persistent";
                return result;
            }
        }
    }
    for (auto& node : result.nodes) {
        for (const auto& dep : node.deps) {
            const int dep_idx = result.index.at(dep);
            result.nodes[static_cast<std::size_t>(dep_idx)].dependents.push_back(node.name);
        }
    }
    result.ok = true;
    return result;
}

std::string redact_secrets_copy(std::string text, const std::vector<std::string>& secrets) {
    for (const auto& secret : secrets) {
        if (secret.empty()) continue;
        std::size_t position = 0;
        while ((position = text.find(secret, position)) != std::string::npos) {
            text.replace(position, secret.size(), "[redacted]");
            position += 10;
        }
    }
    return text;
}

struct CacheRuntime {
    bool local_read = true;
    bool local_write = true;
    RemoteCacheSettings remote;
};

struct WatchServiceRecord {
    long long pid = 0;
    fs::path log_path;
    std::string fingerprint;
    int generation = 1;
};

struct WatchServiceState {
    std::mutex mutex;
    std::map<std::string, WatchServiceRecord> records;
};

WatchServiceState& watch_service_state() {
    static WatchServiceState state;
    return state;
}

std::string watch_service_key(const fs::path& root, const std::string& task) {
    return root.lexically_normal().generic_string() + "\x1f" + task;
}

bool watch_services_enabled() {
    const char* value = std::getenv("NIFT_WATCH_SERVICES");
    return value != nullptr && std::string(value) == "1";
}

int watch_service_generation(const fs::path& root, const std::string& task) {
    if (!watch_services_enabled()) return 0;
    std::lock_guard<std::mutex> guard(watch_service_state().mutex);
    auto found = watch_service_state().records.find(watch_service_key(root, task));
    return found == watch_service_state().records.end() ? 0 : found->second.generation;
}

void terminate_watch_service_process(long long pid) {
#ifndef _WIN32
    if (pid <= 0) return;
    ::kill(static_cast<pid_t>(-pid), SIGTERM);
    for (int i = 0; i < 200; ++i) {
        int status = 0;
        const pid_t result = ::waitpid(static_cast<pid_t>(pid), &status, WNOHANG);
        if (result == static_cast<pid_t>(pid)) return;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    ::kill(static_cast<pid_t>(-pid), SIGKILL);
    int status = 0;
    ::waitpid(static_cast<pid_t>(pid), &status, 0);
#else
    (void)pid;
#endif
}

void stop_watch_services_for_root(const fs::path& root) {
    std::vector<WatchServiceRecord> records;
    {
        std::lock_guard<std::mutex> guard(watch_service_state().mutex);
        const std::string prefix = root.lexically_normal().generic_string() + "\x1f";
        for (auto it = watch_service_state().records.begin(); it != watch_service_state().records.end();) {
            if (it->first.rfind(prefix, 0) == 0) {
                records.push_back(it->second);
                it = watch_service_state().records.erase(it);
            } else ++it;
        }
    }
    for (const auto& record : records) terminate_watch_service_process(record.pid);
}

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
        load_input_hash_cache();
    }

    const fs::path& root() const { return root_; }
    const Config& config() const { return config_; }
    ~Runner() { stop_services(); }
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
        input_pattern_cache_.clear();
        // File content hashes remain valid because lookups compare a metadata
        // signature that includes ctime/change time (POSIX/Windows).
    }

    void load_input_hash_cache() {
        file_hash_cache_.load(root_ / ".nift" / "tasks" / "fingerprints" /
                              "file-hashes-v1.tsv");
    }

    void save_input_hash_cache() {
        if (!options_.dry_run)
            file_hash_cache_.save(root_ / ".nift" / "tasks" / "fingerprints" /
                                  "file-hashes-v1.tsv");
    }

    struct ServiceHandle {
        std::string task;
        long long pid = 0;
        std::filesystem::path log_path;
        bool exited = false;
        int exit_code = 0;
        long long started_ms = 0;
    };

    bool start_service_process(const std::string& task_name, const std::string& command,
                               const std::filesystem::path& cwd,
                               const std::map<std::string, std::string>& env_overrides,
                               bool replace_env, long long& pid_out,
                               std::filesystem::path& log_path, std::string& error);
    void stop_services();
    void stop_service_for_pid(long long pid);
    void cancel_service(ServiceHandle& service);
    bool check_service_failures(std::string& error) const;

    void build_environment(const TaskDefinition& task, ProcessSpec& spec,
                           std::vector<std::string>& secret_values) const;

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
    std::map<std::string, std::string> probe_outputs_;
    std::mutex result_mutex_;
    std::map<std::string, std::string> result_fingerprints_;
    std::map<std::string, std::string> content_fingerprints_;
    std::mutex input_cache_mutex_;
    std::map<std::string, InputSnapshotPtr> input_scan_cache_;
    SharedInputPatternCache input_pattern_cache_;
    std::map<std::string, std::map<std::string, InputEntry>> external_scan_cache_;
    std::mutex lockfile_cache_mutex_;
    std::map<std::string, std::string> lockfile_digest_cache_;
    SharedInputHashCache file_hash_cache_;
    std::mutex persistent_probe_mutex_;
    std::map<std::string, std::string> persistent_probe_memory_;
    std::mutex diagnostic_mutex_;
    std::vector<std::string> diagnostics_;
    mutable std::mutex services_mutex_;
    mutable std::vector<ServiceHandle> services_;

    struct ProbeOutcome {
        std::string digest;
        bool success = false;
        std::string output;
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
                        cached == persistent_probe_success_.end() ? true : cached->second,
                        probe_outputs_[found->second]};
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
        std::string output;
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
                std::ifstream capture_in(path, std::ios::binary);
                if (capture_in) {
                    std::string chunk(65536, '\0');
                    capture_in.read(&chunk[0], static_cast<std::streamsize>(chunk.size()));
                    chunk.resize(static_cast<std::size_t>(capture_in.gcount()));
                    output += std::string(label) + ": " + chunk;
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
            probe_outputs_[value] = output;
            probe_inflight_.erase(cache_key);
        }
        probe_cv_.notify_all();
        return ProbeOutcome{value, success, output};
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
        for (const auto& item : fingerprint_inputs(current)) {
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
            if (!fingerprint_inputs(current).count(item.first))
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
        for (const auto& item : current.lockfile_hashes) {
            const auto old = previous.lockfile_hashes.find(item.first);
            if (old == previous.lockfile_hashes.end() || old->second != item.second)
                reasons.push_back(Reason{"lockfile-changed", item.first, {}, {}});
        }
        for (const auto& item : previous.lockfile_hashes) {
            if (!current.lockfile_hashes.count(item.first))
                reasons.push_back(Reason{"lockfile-changed", item.first, {}, {}});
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

void Runner::build_environment(const TaskDefinition& task, ProcessSpec& spec,
                               std::vector<std::string>& secret_values) const {
    std::set<std::string> secret_names;
    for (const auto& name : config_.task_env_secrets) secret_names.insert(name);
    for (const auto& name : task.env_secret) secret_names.insert(name);
    for (const auto& name : secret_names) {
        const auto declared = task.env.find(name);
        if (declared != task.env.end()) {
            if (!declared->second.empty()) secret_values.push_back(declared->second);
        } else if (const char* value = std::getenv(name.c_str())) {
            if (value != nullptr && *value != '\0') secret_values.push_back(value);
        }
    }
    const std::string mode = task.env_mode.empty() ? config_.task_env_mode : task.env_mode;
    if (mode == "inherit" || mode.empty()) {
        spec.replace_env = false;
        for (const auto& item : task.env) spec.env[item.first] = item.second;
        return;
    }
    std::set<std::string> allowed;
    const std::vector<std::string> essentials = {
#ifdef _WIN32
        "SystemRoot", "SYSTEMROOT", "ComSpec", "COMSPEC", "PATHEXT", "WINDIR", "TEMP", "TMP",
        "USERPROFILE", "HOMEDRIVE", "HOMEPATH", "OS", "NUMBER_OF_PROCESSORS",
        "PROCESSOR_ARCHITECTURE", "PROGRAMFILES", "PROGRAMDATA", "APPDATA", "LOCALAPPDATA"
#else
        "PATH", "HOME", "TMPDIR", "TMP", "TEMP", "LANG", "LC_ALL", "LC_CTYPE", "USER", "LOGNAME"
#endif
    };
    for (const auto& name : essentials) allowed.insert(name);
    for (const auto& name : config_.task_env_allow) allowed.insert(name);
    for (const auto& name : task.env_allow) allowed.insert(name);
    for (const auto& name : task.env_inputs) allowed.insert(name);
    for (const auto& item : task.env) allowed.insert(item.first);
    if (mode == "passthrough") {
        for (const auto& name : config_.task_env_passthrough) allowed.insert(name);
        for (const auto& name : task.env_pass_through) allowed.insert(name);
    }
    std::map<std::string, std::string> environment;
    for (const auto& name : allowed) {
        if (const char* value = std::getenv(name.c_str())) {
            environment[name] = value;
        }
    }
    for (const auto& item : task.env) environment[item.first] = item.second;
    spec.replace_env = true;
    spec.env = std::move(environment);
}

bool Runner::start_service_process(const std::string& task_name, const std::string& command,
                                   const fs::path& cwd,
                                   const std::map<std::string, std::string>& env_overrides,
                                   bool replace_env, long long& pid_out,
                                   fs::path& log_path, std::string& error) {
#ifndef _WIN32
    const fs::path log_dir = root_ / ".nift" / "tasks" / "services";
    std::error_code dir_ec;
    fs::create_directories(log_dir, dir_ec);
    if (dir_ec) {
        error = "cannot create persistent service log directory: " + dir_ec.message();
        return false;
    }
    std::string safe_name;
    for (unsigned char c : task_name)
        safe_name.push_back((std::isalnum(c) || c == '-' || c == '_' || c == '.') ?
                            static_cast<char>(c) : '_');
    if (safe_name.empty()) safe_name = "service";
    log_path = log_dir / (safe_name + ".log");
    std::map<std::string, std::string> vars;
    if (!replace_env) {
        for (char** p = environ; p && *p; ++p) {
            std::string entry = *p;
            const auto eq = entry.find('=');
            if (eq != std::string::npos) vars[entry.substr(0, eq)] = entry.substr(eq + 1);
        }
    }
    for (const auto& item : env_overrides) vars[item.first] = item.second;
    std::vector<std::string> argv_storage = {"/bin/sh", "-c", command};
    std::vector<char*> argv;
    for (auto& item : argv_storage) argv.push_back(item.data());
    argv.push_back(nullptr);
    std::vector<std::string> env_storage;
    for (const auto& item : vars) env_storage.push_back(item.first + "=" + item.second);
    std::vector<char*> envp;
    for (auto& item : env_storage) envp.push_back(item.data());
    envp.push_back(nullptr);
    const std::string cwd_string = cwd.generic_string();
    const std::string log_string = log_path.generic_string();
    const pid_t pid = ::fork();
    if (pid < 0) {
        error = "cannot fork persistent service";
        return false;
    }
    if (pid == 0) {
        ::setsid();
        const int null_fd = ::open("/dev/null", O_RDONLY);
        if (null_fd >= 0) { ::dup2(null_fd, STDIN_FILENO); if (null_fd > 2) ::close(null_fd); }
        const int log_fd = ::open(log_string.c_str(), O_WRONLY | O_CREAT | O_APPEND, 0600);
        if (log_fd >= 0) {
            ::dup2(log_fd, STDOUT_FILENO);
            ::dup2(log_fd, STDERR_FILENO);
            if (log_fd > 2) ::close(log_fd);
        }
        if (::chdir(cwd_string.c_str()) != 0) ::_exit(126);
        ::execve("/bin/sh", argv.data(), envp.data());
        ::_exit(127);
    }
    pid_out = static_cast<long long>(pid);
    ServiceHandle handle;
    handle.task = task_name;
    handle.pid = pid_out;
    handle.log_path = log_path;
    handle.started_ms = elapsed_ms(Clock::now());
    {
        std::lock_guard<std::mutex> guard(services_mutex_);
        services_.push_back(std::move(handle));
    }
    return true;
#else
    (void)task_name; (void)command; (void)cwd; (void)env_overrides; (void)replace_env;
    (void)pid_out; (void)log_path;
    error = "persistent services are not implemented on Windows in this candidate";
    return false;
#endif
}

void Runner::cancel_service(ServiceHandle& service) {
    (void)service;
#ifndef _WIN32
    if (service.exited || service.pid <= 0) return;
    ::kill(static_cast<pid_t>(-service.pid), SIGTERM);
    for (int i = 0; i < 200; ++i) {
        int status = 0;
        const pid_t result = ::waitpid(static_cast<pid_t>(service.pid), &status, WNOHANG);
        if (result == static_cast<pid_t>(service.pid)) {
            service.exited = true;
            service.exit_code = WIFEXITED(status) ? WEXITSTATUS(status)
                               : (WIFSIGNALED(status) ? 128 + WTERMSIG(status) : 1);
            return;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    ::kill(static_cast<pid_t>(-service.pid), SIGKILL);
    int status = 0;
    ::waitpid(static_cast<pid_t>(service.pid), &status, 0);
    service.exited = true;
    service.exit_code = 137;
#endif
}

void Runner::stop_services() {
    std::lock_guard<std::mutex> guard(services_mutex_);
#ifndef _WIN32
    if (!watch_services_enabled()) {
        for (auto it = services_.rbegin(); it != services_.rend(); ++it) {
            if (!it->exited) cancel_service(*it);
        }
    }
#endif
    services_.clear();
}

void Runner::stop_service_for_pid(long long pid) {
    std::lock_guard<std::mutex> guard(services_mutex_);
#ifndef _WIN32
    for (auto it = services_.begin(); it != services_.end(); ++it) {
        if (it->pid != pid) continue;
        if (!it->exited) cancel_service(*it);
        services_.erase(it);
        if (watch_services_enabled()) {
            std::lock_guard<std::mutex> watch_guard(watch_service_state().mutex);
            for (auto record = watch_service_state().records.begin();
                 record != watch_service_state().records.end();) {
                if (record->second.pid == pid) record = watch_service_state().records.erase(record);
                else ++record;
            }
        }
        return;
    }
#else
    (void)pid;
#endif
}

bool Runner::check_service_failures(std::string& error) const {
    (void)error;
    std::lock_guard<std::mutex> guard(services_mutex_);
#ifndef _WIN32
    for (const auto& service : services_) {
        if (service.exited) {
            error = "persistent service '" + service.task + "' exited with status " +
                    std::to_string(service.exit_code) + " (log: " +
                    service.log_path.lexically_relative(root_).generic_string() + ")";
            return false;
        }
        int status = 0;
        const pid_t result = ::waitpid(static_cast<pid_t>(service.pid), &status, WNOHANG);
        if (result == 0) continue;
        if (result == static_cast<pid_t>(service.pid)) {
            auto& mutable_service = const_cast<ServiceHandle&>(service);
            mutable_service.exited = true;
            mutable_service.exit_code = WIFEXITED(status) ? WEXITSTATUS(status)
                                       : (WIFSIGNALED(status) ? 128 + WTERMSIG(status) : 1);
            error = "persistent service '" + service.task + "' exited with status " +
                    std::to_string(mutable_service.exit_code) + " (log: " +
                    service.log_path.lexically_relative(root_).generic_string() + ")";
            return false;
        }
    }
#endif
    return true;
}

namespace {
bool valid_sha256_text(const std::string& value) {
    if (value.size() != 64) return false;
    for (unsigned char c : value) {
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
    }
    return true;
}
}

namespace {
std::string lockfile_trim(std::string value) {
    while (!value.empty() && (value.back() == ' ' || value.back() == '\t' || value.back() == '\r' || value.back() == '\n'))
        value.pop_back();
    std::size_t begin = 0;
    while (begin < value.size() && (value[begin] == ' ' || value[begin] == '\t')) ++begin;
    return value.substr(begin);
}
std::vector<std::string> lockfile_lines(const std::string& text) {
    std::vector<std::string> lines;
    std::istringstream in(text);
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        lines.push_back(std::move(line));
    }
    return lines;
}
std::size_t lockfile_indent(const std::string& line) {
    std::size_t n = 0;
    while (n < line.size() && line[n] == ' ') ++n;
    return n;
}
std::string lockfile_unquote(std::string value) {
    value = lockfile_trim(std::move(value));
    if (value.size() >= 2 && ((value.front() == '"' && value.back() == '"') ||
                              (value.front() == '\'' && value.back() == '\'')))
        return value.substr(1, value.size() - 2);
    return value;
}
bool lockfile_starts(const std::string& value, const std::string& prefix) {
    return value.size() >= prefix.size() && value.compare(0, prefix.size(), prefix) == 0;
}
std::string lockfile_python_name(std::string value) {
    value = lockfile_trim(std::move(value));
    std::size_t end = value.find_first_of("=<>!~[; \t");
    if (end != std::string::npos) value.resize(end);
    std::transform(value.begin(), value.end(), value.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return value;
}
bool lockfile_seed_matches(const std::vector<std::string>& seeds, const std::string& name) {
    if (name.empty()) return false;
    auto lower = [](std::string v) {
        std::transform(v.begin(), v.end(), v.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        return v;
    };
    const std::string lowered = lower(name);
    for (const auto& seed : seeds) {
        if (seed.empty()) continue;
        const std::string lowered_seed = lower(seed);
        if (lowered == lowered_seed) return true;
        if (lowered_seed.find(':') != std::string::npos && lowered_seed.size() > lowered.size() &&
            lowered_seed.compare(lowered_seed.size() - lowered.size() - 1, lowered.size() + 1, ":" + lowered) == 0)
            return true;
    }
    return false;
}
std::string lockfile_slice_digest(const fs::path& root, const Config& config,
                                  const TaskDefinition& task, const std::string& lockfile,
                                  std::string& error) {
    const fs::path path = root / lockfile;
    std::error_code ec;
    const std::string filename = fs::path(lockfile).filename().string();
    if (!fs::exists(path, ec)) {
        return sha256_text("lockfile-missing:" + lockfile);
    }
    const WorkspaceProject* workspace_project = nullptr;
    for (const auto& project : config.workspace_projects) {
        if (project.id == task.project_id) { workspace_project = &project; break; }
    }
    const std::string project_path = workspace_project != nullptr
        ? workspace_project->path : (task.project_path.empty() ? std::string() : task.project_path);
    std::vector<std::string> seeds;
    if (workspace_project != nullptr) {
        if (!workspace_project->package_name.empty()) seeds.push_back(workspace_project->package_name);
        for (const auto& name : workspace_project->dependency_names) seeds.push_back(name);
    }
    auto add_seed = [&](const std::string& raw) {
        if (raw.empty()) return;
        if (std::find(seeds.begin(), seeds.end(), raw) == seeds.end()) seeds.push_back(raw);
    };
    // Fall back to parsing the project's own manifest when workspace metadata
    // did not supply dependency names (for example single-project workspaces).
    const fs::path project_dir = root / project_path;
    {
        std::error_code manifest_ec;
        if (fs::is_regular_file(project_dir / "package.json", manifest_ec)) {
            json::Document pkg; std::string parse_error;
            if (load_json_file(project_dir / "package.json", pkg, parse_error) && pkg.is_object()) {
                if (pkg.has("name") && pkg["name"].is_string()) add_seed(pkg["name"].string);
                for (const char* key : {"dependencies", "devDependencies", "peerDependencies", "optionalDependencies"})
                    if (pkg.has(key) && pkg[key].is_object())
                        for (const auto& dep : pkg[key].object) add_seed(dep.first);
            }
        }
        if (fs::is_regular_file(project_dir / "Cargo.toml", manifest_ec)) {
            const auto text = filesystem::read_file_checked(project_dir / "Cargo.toml");
            if (text) {
                std::istringstream in(*text); std::string line; std::string section; bool in_deps = false;
                while (std::getline(in, line)) {
                    const std::string trimmed = lockfile_trim(line);
                    if (trimmed.size() > 2 && trimmed.front() == '[' && trimmed.back() == ']') {
                        section = trimmed;
                        in_deps = trimmed.find("dependencies") != std::string::npos;
                        continue;
                    }
                    if (section == "[package]" && trimmed.rfind("name", 0) == 0) {
                        const std::size_t q = trimmed.find('"');
                        if (q != std::string::npos) {
                            const std::size_t q2 = trimmed.find('"', q + 1);
                            if (q2 != std::string::npos) add_seed(trimmed.substr(q + 1, q2 - q - 1));
                        }
                    } else if (in_deps) {
                        const std::size_t eq = trimmed.find('=');
                        if (eq != std::string::npos) add_seed(lockfile_trim(trimmed.substr(0, eq)));
                    }
                }
            }
        }
        if (fs::is_regular_file(project_dir / "pyproject.toml", manifest_ec)) {
            const auto text = filesystem::read_file_checked(project_dir / "pyproject.toml");
            if (text) {
                std::istringstream in(*text); std::string line; std::string section;
                std::regex quoted(R"(["']([A-Za-z0-9_.-]+))");
                while (std::getline(in, line)) {
                    const std::string trimmed = lockfile_trim(line);
                    if (trimmed.size() > 2 && trimmed.front() == '[' && trimmed.back() == ']') {
                        section = trimmed;
                        continue;
                    }
                    if (section == "[project]" || section == "[tool.poetry]" ||
                        section == "[tool.poetry.dependencies]" || section == "[project.optional-dependencies]") {
                        const std::size_t eq = trimmed.find('=');
                        if (eq != std::string::npos) {
                            const std::string key = lockfile_trim(trimmed.substr(0, eq));
                            const std::string value = lockfile_trim(trimmed.substr(eq + 1));
                            if (key == "name") {
                                const std::size_t q = value.find_first_of("\"'");
                                if (q != std::string::npos) {
                                    const std::size_t q2 = value.find(value[q], q + 1);
                                    if (q2 != std::string::npos) add_seed(value.substr(q + 1, q2 - q - 1));
                                }
                            } else if (key == "dependencies" || section == "[tool.poetry.dependencies]") {
                                if (section == "[tool.poetry.dependencies]" && !key.empty() && key != "python")
                                    add_seed(lockfile_python_name(key));
                                for (std::sregex_iterator it(value.begin(), value.end(), quoted), end2; it != end2; ++it) {
                                    std::string token = (*it)[1].str();
                                    if (token.empty() || token.find_first_of("0123456789") == 0) continue;
                                    add_seed(lockfile_python_name(token));
                                }
                            }
                        } else if (!trimmed.empty() && trimmed.front() != '#') {
                            // Multiline dependency arrays: collect quoted requirements.
                            for (std::sregex_iterator it(trimmed.begin(), trimmed.end(), quoted), end2; it != end2; ++it) {
                                std::string token = (*it)[1].str();
                                if (token.empty() || token.find_first_of("0123456789") == 0) continue;
                                add_seed(lockfile_python_name(token));
                            }
                        }
                    }
                }
            }
        }
        if (fs::is_regular_file(project_dir / "go.mod", manifest_ec)) {
            const auto text = filesystem::read_file_checked(project_dir / "go.mod");
            if (text) {
                std::istringstream in(*text); std::string line; bool in_require = false;
                while (std::getline(in, line)) {
                    const std::string trimmed = lockfile_trim(line);
                    if (trimmed.rfind("module ", 0) == 0) add_seed(lockfile_trim(trimmed.substr(7)));
                    else if (trimmed.rfind("require (", 0) == 0) in_require = true;
                    else if (in_require && trimmed == ")") in_require = false;
                    else if (in_require || trimmed.rfind("require ", 0) == 0) {
                        std::istringstream parts(trimmed.rfind("require ", 0) == 0 ? trimmed.substr(8) : trimmed);
                        std::string name; parts >> name; add_seed(name);
                    }
                }
            }
        }
        if (fs::is_directory(project_dir, manifest_ec)) {
            for (fs::directory_iterator it(project_dir, manifest_ec), end; !manifest_ec && it != end; it.increment(manifest_ec)) {
                if (it->path().extension() != ".csproj") continue;
                const auto text = filesystem::read_file_checked(it->path());
                if (!text) break;
                std::regex pkg_re(R"(<PackageReference[^>]*Include\s*=\s*\"([^\"]+)\")");
                for (std::sregex_iterator ri(text->begin(), text->end(), pkg_re), end2; ri != end2; ++ri)
                    add_seed((*ri)[1].str());
                break;
            }
        }
        if (fs::is_regular_file(project_dir / "pom.xml", manifest_ec)) {
            const auto text = filesystem::read_file_checked(project_dir / "pom.xml");
            if (text) {
                std::regex id_re(R"(<artifactId>\s*([^<]+?)\s*</artifactId>)");
                for (std::sregex_iterator it(text->begin(), text->end(), id_re), end; it != end; ++it)
                    add_seed(lockfile_trim((*it)[1].str()));
            }
        }
        const fs::path gradle_file = fs::is_regular_file(project_dir / "build.gradle", manifest_ec)
            ? project_dir / "build.gradle" : project_dir / "build.gradle.kts";
        if (fs::is_regular_file(gradle_file, manifest_ec)) {
            const auto text = filesystem::read_file_checked(gradle_file);
            if (text) {
                std::regex dep_re(R"((?:implementation|api|compileOnly|runtimeOnly|testImplementation|annotationProcessor)\s*[\('\"]+([A-Za-z0-9_.-]+):([A-Za-z0-9_.-]+))");
                for (std::sregex_iterator it(text->begin(), text->end(), dep_re), end; it != end; ++it) {
                    add_seed((*it)[1].str() + ":" + (*it)[2].str());
                    add_seed((*it)[2].str());
                }
            }
        }
    }
    std::string lock_text;
    {
        const auto bytes = filesystem::read_file_checked(path);
        if (!bytes) { error = "cannot read lockfile " + lockfile; return {}; }
        lock_text = *bytes;
    }
    auto finish_slice = [&](const std::string& domain, const std::map<std::string, std::string>& entries,
                            const std::string& extra_key = {}, const std::string& extra_value = {}) -> std::string {
        DigestWriter digest(domain);
        digest.field("lockfile", filename);
        if (!extra_key.empty()) digest.field(extra_key, extra_value);
        for (const auto& item : entries) {
            digest.field("entry", item.first);
            digest.field("content", item.second);
        }
        return digest.hex();
    };
    auto fallback_full = [&]() -> std::string {
        DigestWriter digest("nift-lockfile-full-v1");
        digest.field("lockfile", lockfile);
        digest.field("sha256", sha256_text(lock_text));
        return digest.hex();
    };

    // npm package-lock v2/v3 closure slice (existing contract).
    if (filename == "package-lock.json") {
        json::Document document;
        if (nift_json::parse(lock_text, document, error) && document.is_object() &&
            document.has("packages") && document["packages"].is_object()) {
            const auto& packages = document["packages"].object;
            std::unordered_map<std::string, const json::Document*> package_index;
            package_index.reserve(packages.size());
            std::unordered_map<std::string, std::string> node_modules_suffix_index;
            node_modules_suffix_index.reserve(packages.size());
            for (const auto& entry : packages) {
                package_index.emplace(entry.first, &entry.second);
                std::size_t position = 0;
                while ((position = entry.first.find("/node_modules/", position)) !=
                       std::string::npos) {
                    node_modules_suffix_index.emplace(entry.first.substr(position), entry.first);
                    ++position;
                }
            }
            auto find_package = [&](const std::string& key) -> const json::Document* {
                const auto found = package_index.find(key);
                return found == package_index.end() ? nullptr : found->second;
            };
            if (find_package(project_path) != nullptr) {
                std::map<std::string, std::string> selected;
                std::deque<std::string> pending_packages;
                pending_packages.push_back(project_path);
                std::set<std::string> visited_keys;
                bool complete = true;
                while (!pending_packages.empty()) {
                    const std::string key = pending_packages.front();
                    pending_packages.pop_front();
                    if (!visited_keys.insert(key).second) continue;
                    const json::Document* entry = find_package(key);
                    if (entry == nullptr) { complete = false; break; }
                    selected[key] = entry->dump();
                    if (entry->is_object() && entry->has("link") && (*entry)["link"].is_bool() &&
                        (*entry)["link"].boolean && entry->has("resolved") && (*entry)["resolved"].is_string()) {
                        const std::string target = (*entry)["resolved"].string;
                        if (find_package(target) != nullptr) pending_packages.push_back(target);
                        else { complete = false; break; }
                    }
                    std::set<std::string> names;
                    for (const char* field : {"dependencies", "devDependencies",
                                              "peerDependencies", "optionalDependencies"}) {
                        if (!entry->is_object() || !entry->has(field) || !(*entry)[field].is_object()) continue;
                        for (const auto& dep : (*entry)[field].object) names.insert(dep.first);
                    }
                    for (const auto& name : names) {
                        std::vector<std::string> candidates;
                        std::string ancestor = key;
                        while (true) {
                            if (!ancestor.empty() && fs::path(ancestor).filename() != "node_modules")
                                candidates.push_back(ancestor + "/node_modules/" + name);
                            const std::size_t slash = ancestor.rfind('/');
                            if (slash == std::string::npos) break;
                            ancestor = ancestor.substr(0, slash);
                        }
                        candidates.push_back("node_modules/" + name);
                        std::string found_key;
                        for (const auto& candidate : candidates)
                            if (package_index.find(candidate) != package_index.end()) {
                                found_key = candidate;
                                break;
                            }
                        if (found_key.empty()) {
                            const auto suffix_found =
                                node_modules_suffix_index.find("/node_modules/" + name);
                            if (suffix_found != node_modules_suffix_index.end())
                                found_key = suffix_found->second;
                        }
                        if (!found_key.empty()) pending_packages.push_back(found_key);
                    }
                }
                if (complete) {
                    std::string version;
                    if (document.has("lockfileVersion") && document["lockfileVersion"].is_number())
                        version = std::to_string(document["lockfileVersion"].num);
                    return finish_slice("nift-lockfile-slice-v1", selected, "lockfileVersion", version);
                }
            }
        }
        return fallback_full();
    }

    // pnpm-lock.yaml: importer block plus transitive package/snapshot closure.
    if (filename == "pnpm-lock.yaml") {
        const auto lines = lockfile_lines(lock_text);
        auto section_bounds = [&](const std::string& name) -> std::pair<std::size_t, std::size_t> {
            for (std::size_t i = 0; i < lines.size(); ++i) {
                if (lockfile_trim(lines[i]) == name + ":" && lockfile_indent(lines[i]) == 0) {
                    std::size_t j = i + 1;
                    while (j < lines.size() && (lines[j].empty() || lockfile_trim(lines[j]).empty() ||
                                                lockfile_indent(lines[j]) > 0)) ++j;
                    return {i + 1, j};
                }
            }
            return {0, 0};
        };
        const std::string wanted = project_path.empty() ? std::string(".") : project_path;
        auto imp = section_bounds("importers");
        std::string importer_block;
        std::set<std::string> importer_deps;
        if (imp.first < imp.second) {
            for (std::size_t i = imp.first; i < imp.second; ++i) {
                if (lockfile_indent(lines[i]) != 2) continue;
                const std::string trimmed = lockfile_trim(lines[i]);
                if (!lockfile_starts(trimmed, "") || trimmed.empty() || trimmed.back() != ':') continue;
                const std::string key = lockfile_unquote(trimmed.substr(0, trimmed.size() - 1));
                if (key != wanted && !(wanted == "." && (key == "" || key == "."))) continue;
                std::size_t j = i + 1;
                while (j < imp.second && (lines[j].empty() || lockfile_trim(lines[j]).empty() ||
                                          lockfile_indent(lines[j]) > 2)) ++j;
                for (std::size_t k = i; k < j; ++k) importer_block += lines[k] + "\n";
                for (std::size_t k = i + 1; k < j; ++k) {
                    const std::string t = lockfile_trim(lines[k]);
                    if (t == "dependencies:" || t == "devDependencies:" || t == "optionalDependencies:") {
                        const std::size_t base_indent = lockfile_indent(lines[k]);
                        for (std::size_t m = k + 1; m < j; ++m) {
                            if (lines[m].empty() || lockfile_trim(lines[m]).empty()) continue;
                            const std::size_t ind = lockfile_indent(lines[m]);
                            if (ind <= base_indent) break;
                            const std::string mt = lockfile_trim(lines[m]);
                            const std::size_t colon = mt.find(':');
                            if (colon == std::string::npos) continue;
                            const std::string name = lockfile_unquote(mt.substr(0, colon));
                            if (!name.empty()) importer_deps.insert(name);
                        }
                    }
                }
                break;
            }
        }
        struct PnpmEntry { std::string key; std::string text; std::vector<std::string> deps; };
        auto parse_entries = [&](const std::string& section) {
            std::map<std::string, std::vector<PnpmEntry>> by_name;
            auto bounds = section_bounds(section);
            if (bounds.first >= bounds.second) return by_name;
            for (std::size_t i = bounds.first; i < bounds.second; ++i) {
                if (lines[i].empty() || lockfile_trim(lines[i]).empty()) continue;
                if (lockfile_indent(lines[i]) != 2) continue;
                const std::string trimmed = lockfile_trim(lines[i]);
                if (trimmed.empty() || trimmed.back() != ':') continue;
                std::string key = lockfile_unquote(trimmed.substr(0, trimmed.size() - 1));
                std::size_t j = i + 1;
                while (j < bounds.second && (lines[j].empty() || lockfile_trim(lines[j]).empty() ||
                                             lockfile_indent(lines[j]) > 2)) ++j;
                std::string block;
                for (std::size_t k = i; k < j; ++k) block += lines[k] + "\n";
                std::string normalized = key;
                if (!normalized.empty() && normalized.front() == '/') normalized.erase(normalized.begin());
                std::size_t at = normalized.rfind('@');
                std::string name = at == std::string::npos || at == 0 ? normalized : normalized.substr(0, at);
                if (name.empty()) continue;
                PnpmEntry entry; entry.key = key; entry.text = block;
                for (std::size_t k = i + 1; k < j; ++k) {
                    const std::string t = lockfile_trim(lines[k]);
                    if (t == "dependencies:" || t == "optionalDependencies:") {
                        const std::size_t base_indent = lockfile_indent(lines[k]);
                        for (std::size_t m = k + 1; m < j; ++m) {
                            if (lines[m].empty() || lockfile_trim(lines[m]).empty()) continue;
                            if (lockfile_indent(lines[m]) <= base_indent) break;
                            const std::string mt = lockfile_trim(lines[m]);
                            const std::size_t colon = mt.find(':');
                            if (colon == std::string::npos) continue;
                            std::string dep = lockfile_unquote(mt.substr(0, colon));
                            if (!dep.empty()) entry.deps.push_back(dep);
                        }
                    }
                }
                by_name[name].push_back(std::move(entry));
                i = j - 1;
            }
            return by_name;
        };
        auto packages = parse_entries("packages");
        auto snapshots = parse_entries("snapshots");
        if (packages.empty() && snapshots.empty()) return fallback_full();
        std::set<std::string> pending;
        std::set<std::string> selected;
        for (const auto& name : seeds) pending.insert(name);
        for (const auto& name : importer_deps) pending.insert(name);
        for (const auto& name : importer_deps) selected.insert(name);
        while (!pending.empty()) {
            const std::string name = *pending.begin();
            pending.erase(pending.begin());
            for (const auto& [map_name, map] : {std::make_pair(std::string("packages"), &packages),
                                                std::make_pair(std::string("snapshots"), &snapshots)}) {
                const auto& found = map->find(name);
                if (found == map->end()) continue;
                selected.insert(name);
                for (const auto& entry : found->second)
                    for (const auto& dep : entry.deps)
                        if (!selected.count(dep)) pending.insert(dep);
            }
        }
        std::map<std::string, std::string> entries;
        entries["importers/" + wanted] = importer_block;
        for (const auto& [name, list] : packages)
            if (selected.count(name)) for (const auto& e : list) entries["packages/" + e.key] = e.text;
        for (const auto& [name, list] : snapshots)
            if (selected.count(name)) for (const auto& e : list) entries["snapshots/" + e.key] = e.text;
        if (entries.size() <= 1 && !importer_block.empty() && importer_deps.empty()) return fallback_full();
        if (entries.size() <= 1 && seeds.empty()) return fallback_full();
        return finish_slice("nift-lockfile-slice-v2-pnpm", entries);
    }

    // Yarn classic/berry lockfile block slice.
    if (filename == "yarn.lock") {
        struct YarnEntry { std::vector<std::string> names; std::string text; std::vector<std::string> deps; };
        const auto lines = lockfile_lines(lock_text);
        std::vector<YarnEntry> entries;
        std::size_t i = 0;
        while (i < lines.size()) {
            if (lines[i].empty() || lockfile_trim(lines[i]).empty() || lockfile_trim(lines[i]).rfind("#", 0) == 0) { ++i; continue; }
            if (!lines[i].empty() && lines[i][0] == ' ') { ++i; continue; }
            const std::string header = lockfile_trim(lines[i]);
            if (header.empty() || header.back() != ':') { ++i; continue; }
            YarnEntry entry;
            entry.text = lines[i] + "\n";
            std::size_t line_end = i + 1;
            while (line_end < lines.size() && (lines[line_end].empty() || lockfile_trim(lines[line_end]).empty()))
                ++line_end;
            while (line_end < lines.size() && !lines[line_end].empty() && lines[line_end][0] == ' ') {
                entry.text += lines[line_end] + "\n";
                ++line_end;
            }
            std::size_t pos = 0;
            const std::string header_body = header.substr(0, header.size() - 1);
            while (pos <= header_body.size()) {
                const std::size_t comma = header_body.find(',', pos);
                const std::string descriptor = lockfile_unquote(header_body.substr(pos, comma == std::string::npos ? std::string::npos : comma - pos));
                std::string name;
                if (!descriptor.empty()) {
                    if (descriptor.front() == '@') {
                        const std::size_t at = descriptor.find('@', 1);
                        name = at == std::string::npos ? descriptor : descriptor.substr(0, at);
                    } else {
                        const std::size_t at = descriptor.find('@');
                        name = at == std::string::npos ? descriptor : descriptor.substr(0, at);
                    }
                }
                if (!name.empty()) entry.names.push_back(name);
                if (comma == std::string::npos) break;
                pos = comma + 1;
            }
            // dependency names are keys nested under dependencies:/optionalDependencies:
            for (std::size_t k = i + 1; k < line_end; ++k) {
                const std::string t = lockfile_trim(lines[k]);
                if (t == "dependencies:" || t == "optionalDependencies:") {
                    const std::size_t base = lockfile_indent(lines[k]);
                    for (std::size_t m = k + 1; m < line_end; ++m) {
                        if (lines[m].empty() || lockfile_trim(lines[m]).empty()) continue;
                        if (lockfile_indent(lines[m]) <= base) break;
                        std::string mt = lockfile_trim(lines[m]);
                        std::string dep = mt;
                        const std::size_t quote = dep.find_first_of("\"'");
                        if (quote == 0) dep = lockfile_unquote(dep);
                        else {
                            const std::size_t space = dep.find_first_of(": \t");
                            if (space != std::string::npos) dep.resize(space);
                        }
                        const std::size_t colon = dep.find(':');
                        if (colon != std::string::npos) dep.resize(colon);
                        dep = lockfile_unquote(dep);
                        if (!dep.empty()) entry.deps.push_back(dep);
                    }
                }
            }
            if (!entry.names.empty()) entries.push_back(std::move(entry));
            i = line_end;
        }
        std::map<std::string, std::vector<std::size_t>> by_name;
        for (std::size_t idx = 0; idx < entries.size(); ++idx)
            for (const auto& name : entries[idx].names) by_name[name].push_back(idx);
        std::set<std::string> pending(seeds.begin(), seeds.end());
        std::set<std::size_t> selected;
        std::set<std::string> visited_names;
        while (!pending.empty()) {
            const std::string name = *pending.begin();
            pending.erase(pending.begin());
            if (!visited_names.insert(name).second) continue;
            auto found = by_name.find(name);
            if (found == by_name.end()) continue;
            for (std::size_t idx : found->second) {
                if (!selected.insert(idx).second) continue;
                for (const auto& dep : entries[idx].deps)
                    if (!visited_names.count(dep)) pending.insert(dep);
            }
        }
        if (selected.empty()) return fallback_full();
        std::map<std::string, std::string> selected_entries;
        for (std::size_t idx : selected)
            selected_entries[std::to_string(idx) + "/" + entries[idx].names.front()] = entries[idx].text;
        return finish_slice("nift-lockfile-slice-v2-yarn", selected_entries);
    }

    // Bun text lockfile (JSONC) slice; legacy binary lockb falls back whole.
    if (filename == "bun.lock" || filename == "bun.lockb") {
        if (filename == "bun.lockb") return fallback_full();
        json::Document document;
        json::ParseOptions options;
        options.allow_comments = true;
        options.allow_trailing_commas = true;
        if (!json::Document::parse(lock_text, document, error, options) || !document.is_object())
            return fallback_full();
        std::map<std::string, std::string> entries;
        std::vector<std::string> workspace_deps = seeds;
        if (document.has("workspaces") && document["workspaces"].is_object()) {
            const std::string wanted = project_path.empty() ? std::string() : project_path;
            for (const auto& item : document["workspaces"].object) {
                if (item.first != wanted && item.first != "." && !(wanted.empty() && (item.first.empty() || item.first == ".")))
                    continue;
                entries["workspace/" + item.first] = item.second.dump();
                if (item.second.is_object()) {
                    for (const char* key : {"dependencies", "devDependencies", "peerDependencies", "optionalDependencies"})
                        if (item.second.has(key) && item.second[key].is_object())
                            for (const auto& dep : item.second[key].object) workspace_deps.push_back(dep.first);
                }
            }
        }
        struct BunPkg { std::string text; std::vector<std::string> deps; };
        std::map<std::string, BunPkg> packages;
        if (document.has("packages") && document["packages"].is_object()) {
            std::function<void(const json::Document&, std::vector<std::string>&)> collect_deps;
            collect_deps = [&](const json::Document& value, std::vector<std::string>& out) {
                if (value.is_object()) {
                    for (const auto& member : value.object) {
                        if (member.first == "dependencies" || member.first == "optionalDependencies" ||
                            member.first == "peerDependencies") {
                            if (member.second.is_object())
                                for (const auto& dep : member.second.object) out.push_back(dep.first);
                        } else if (member.first == "name" && value.has("dependencies")) {
                            // handled by dependency map
                        }
                    }
                } else if (value.is_array()) {
                    for (const auto& element : value.array) collect_deps(element, out);
                }
            };
            for (const auto& item : document["packages"].object) {
                std::string name = item.first;
                if (name.find('/') == 0) name.erase(name.begin());
                const std::size_t at = name.rfind('@');
                if (at != std::string::npos && at > 0) name = name.substr(0, at);
                BunPkg pkg; pkg.text = item.second.dump();
                collect_deps(item.second, pkg.deps);
                packages[name] = std::move(pkg);
            }
        }
        std::set<std::string> pending(workspace_deps.begin(), workspace_deps.end());
        std::set<std::string> selected;
        while (!pending.empty()) {
            const std::string name = *pending.begin();
            pending.erase(pending.begin());
            auto found = packages.find(name);
            if (found == packages.end()) continue;
            selected.insert(name);
            for (const auto& dep : found->second.deps)
                if (!selected.count(dep)) pending.insert(dep);
        }
        for (const auto& name : selected) entries["package/" + name] = packages[name].text;
        if (entries.empty()) return fallback_full();
        return finish_slice("nift-lockfile-slice-v2-bun", entries);
    }

    // Cargo.lock / uv.lock / poetry.lock TOML package block slices.
    if (filename == "Cargo.lock" || filename == "uv.lock" || filename == "poetry.lock") {
        struct TomlBlock { std::string name; std::string text; std::vector<std::string> deps; };
        auto blocks_from = [&](const std::string& text, const std::string& format) {
            std::vector<TomlBlock> blocks;
            const auto lines = lockfile_lines(text);
            std::size_t i = 0;
            while (i < lines.size()) {
                if (lockfile_trim(lines[i]) != "[[package]]") { ++i; continue; }
                std::size_t j = i + 1;
                while (j < lines.size() && lockfile_trim(lines[j]) != "[[package]]") ++j;
                TomlBlock block;
                for (std::size_t k = i; k < j; ++k) block.text += lines[k] + "\n";
                for (std::size_t k = i + 1; k < j; ++k) {
                    const std::string trimmed = lockfile_trim(lines[k]);
                    if (lockfile_starts(trimmed, "name") && trimmed.find('=') != std::string::npos) {
                        const std::size_t q = trimmed.find_first_of("\"'");
                        if (q != std::string::npos) {
                            const std::size_t q2 = trimmed.find(trimmed[q], q + 1);
                            if (q2 != std::string::npos) block.name = trimmed.substr(q + 1, q2 - q - 1);
                        }
                    }
                    const bool deps_context = trimmed == "dependencies = [" || trimmed == "[package.dependencies]" ||
                        lockfile_starts(trimmed, "dependencies =") || trimmed == "optionalDependencies = [" ||
                        trimmed == "[package.optional-dependencies]";
                    if (deps_context) {
                        if (lockfile_starts(trimmed, "dependencies =") || lockfile_starts(trimmed, "optionalDependencies =")) {
                            if (trimmed.find('[') != std::string::npos && trimmed.find(']') == std::string::npos) {
                                for (std::size_t m = k + 1; m < j && lockfile_trim(lines[m]) != "]"; ++m) {
                                    const std::string mt = lockfile_trim(lines[m]);
                                    if (format == "cargo") {
                                        const std::size_t q = mt.find('"');
                                        if (q != std::string::npos) {
                                            const std::size_t q2 = mt.find('"', q + 1);
                                            if (q2 != std::string::npos) {
                                                std::string dep = mt.substr(q + 1, q2 - q - 1);
                                                dep = lockfile_trim(dep.substr(0, dep.find_first_of(" \t")));
                                                if (!dep.empty()) block.deps.push_back(dep);
                                            }
                                        }
                                    } else {
                                        const std::size_t q = mt.find("name");
                                        if (q != std::string::npos && mt.find('=') != std::string::npos) {
                                            const std::size_t vq = mt.find_first_of("\"'");
                                            if (vq != std::string::npos) {
                                                const std::size_t vq2 = mt.find(mt[vq], vq + 1);
                                                if (vq2 != std::string::npos)
                                                    block.deps.push_back(mt.substr(vq + 1, vq2 - vq - 1));
                                            }
                                        }
                                    }
                                }
                            } else if (format == "cargo") {
                                // Inline array: collect all quoted names.
                                std::size_t q = trimmed.find('[');
                                while (q != std::string::npos) {
                                    const std::size_t q1 = trimmed.find('"', q);
                                    if (q1 == std::string::npos) break;
                                    const std::size_t q2 = trimmed.find('"', q1 + 1);
                                    if (q2 == std::string::npos) break;
                                    std::string dep = trimmed.substr(q1 + 1, q2 - q1 - 1);
                                    dep = lockfile_trim(dep.substr(0, dep.find_first_of(" \t")));
                                    if (!dep.empty()) block.deps.push_back(dep);
                                    q = q2 + 1;
                                }
                            }
                        }
                        if (format != "cargo") {
                            // uv dependency tables have `name = "..."` lines; poetry
                            // dependency tables have key = value lines.
                            for (std::size_t m = k + 1; m < j; ++m) {
                                const std::string mt = lockfile_trim(lines[m]);
                                if (lockfile_starts(mt, "[") && mt != "[package.dependencies]") break;
                                if (mt == "[package.dependencies]" || mt.rfind("dev-dependencies", 0) == 0) continue;
                                if (format == "uv") {
                                    if (lockfile_starts(mt, "name") && mt.find('=') != std::string::npos) {
                                        const std::size_t vq = mt.find_first_of("\"'");
                                        if (vq != std::string::npos) {
                                            const std::size_t vq2 = mt.find(mt[vq], vq + 1);
                                            if (vq2 != std::string::npos)
                                                block.deps.push_back(mt.substr(vq + 1, vq2 - vq - 1));
                                        }
                                    }
                                } else {
                                    const std::size_t eq = mt.find('=');
                                    if (eq == std::string::npos || mt.front() == '[' || mt.front() == '#') continue;
                                    std::string dep = lockfile_unquote(lockfile_trim(mt.substr(0, eq)));
                                    if (!dep.empty() && dep != "python" && dep != "extras")
                                        block.deps.push_back(dep);
                                }
                            }
                        }
                    }
                }
                if (!block.name.empty()) blocks.push_back(std::move(block));
                i = j;
            }
            return blocks;
        };
        const std::string format = filename == "Cargo.lock" ? "cargo" : (filename == "uv.lock" ? "uv" : "poetry");
        auto blocks = blocks_from(lock_text, format);
        if (blocks.empty()) return fallback_full();
        std::map<std::string, std::vector<std::size_t>> by_name;
        for (std::size_t idx = 0; idx < blocks.size(); ++idx) by_name[blocks[idx].name].push_back(idx);
        std::set<std::string> pending(seeds.begin(), seeds.end());
        std::set<std::size_t> selected;
        std::set<std::string> visited;
        while (!pending.empty()) {
            const std::string name = *pending.begin();
            pending.erase(pending.begin());
            if (!visited.insert(name).second) continue;
            auto found = by_name.find(name);
            if (found == by_name.end()) continue;
            for (std::size_t idx : found->second) {
                if (!selected.insert(idx).second) continue;
                for (const auto& dep : blocks[idx].deps)
                    if (!visited.count(dep)) pending.insert(dep);
            }
        }
        if (selected.empty()) return fallback_full();
        std::map<std::string, std::string> entries;
        for (std::size_t idx : selected)
            entries[std::to_string(idx) + "/" + blocks[idx].name] = blocks[idx].text;
        return finish_slice("nift-lockfile-slice-v2-toml-" + format, entries);
    }

    // Pipfile.lock JSON package slice.
    if (filename == "Pipfile.lock") {
        json::Document document;
        if (!nift_json::parse(lock_text, document, error) || !document.is_object()) return fallback_full();
        std::map<std::string, std::string> entries;
        for (const char* section : {"default", "develop"}) {
            if (!document.has(section) || !document[section].is_object()) continue;
            for (const auto& item : document[section].object) {
                if (lockfile_seed_matches(seeds, item.first) || lockfile_seed_matches(seeds, lockfile_python_name(item.first)))
                    entries[std::string(section) + "/" + item.first] = item.second.dump();
            }
        }
        if (entries.empty()) return fallback_full();
        return finish_slice("nift-lockfile-slice-v2-pipfile", entries);
    }

    // requirements.txt: direct requirements plus recursive include files.
    if (filename == "requirements.txt" || filename == "requirements.lock" ||
        (filename.rfind("requirements", 0) == 0 && filename.size() > 4 && filename.substr(filename.size() - 4) == ".txt")) {
        if (seeds.empty()) return fallback_full();
        std::map<std::string, std::string> entries;
        std::set<fs::path> visited_files;
        std::function<void(const fs::path&)> collect = [&](const fs::path& req_path) {
            if (!visited_files.insert(req_path).second) return;
            const auto text = filesystem::read_file_checked(req_path);
            if (!text) return;
            std::istringstream in(*text); std::string line;
            while (std::getline(in, line)) {
                std::string trimmed = lockfile_trim(line);
                const std::size_t hash = trimmed.find('#');
                if (hash != std::string::npos) trimmed = lockfile_trim(trimmed.substr(0, hash));
                if (trimmed.empty()) continue;
                if (lockfile_starts(trimmed, "-r ") || lockfile_starts(trimmed, "--requirement ") ||
                    lockfile_starts(trimmed, "-r") || lockfile_starts(trimmed, "-c ")) {
                    std::string include = trimmed;
                    const std::size_t space = include.find(' ');
                    if (space != std::string::npos) include = lockfile_trim(include.substr(space + 1));
                    else include = lockfile_trim(include.substr(include.rfind("-r") == 0 ? 2 : 3));
                    include = lockfile_unquote(include);
                    if (!include.empty()) collect(req_path.parent_path() / include);
                    continue;
                }
                if (trimmed.front() == '-') continue;
                const std::string name = lockfile_python_name(trimmed);
                if (name.empty()) continue;
                // Match direct or exact package names; namespaced seeds may use extras.
                bool matched = lockfile_seed_matches(seeds, name);
                if (!matched) {
                    for (const auto& seed : seeds) {
                        std::string s = lockfile_python_name(seed);
                        if (s == name) { matched = true; break; }
                    }
                }
                if (matched) entries[req_path.filename().string() + ":" + name] = trimmed;
            }
        };
        collect(path);
        if (entries.empty()) return fallback_full();
        return finish_slice("nift-lockfile-slice-v2-requirements", entries);
    }

    // go.sum module lines for the project's module closure.
    if (filename == "go.sum" || filename == "go.mod") {
        if (filename == "go.mod") return fallback_full();
        std::vector<std::string> module_seeds = seeds;
        std::map<std::string, std::string> entries;
        const auto lines = lockfile_lines(lock_text);
        for (const auto& line : lines) {
            const std::string trimmed = lockfile_trim(line);
            if (trimmed.empty() || trimmed.front() == '#') continue;
            std::istringstream parts(trimmed);
            std::string module; parts >> module;
            bool matched = false;
            for (const auto& seed : module_seeds) {
                if (module == seed || lockfile_starts(module, seed + "/") || lockfile_starts(seed, module + "/")) {
                    matched = true; break;
                }
            }
            if (matched) entries[trimmed] = trimmed;
        }
        if (entries.empty()) return fallback_full();
        return finish_slice("nift-lockfile-slice-v2-gosum", entries);
    }

    // .NET packages.lock.json framework/package closure.
    if (filename == "packages.lock.json") {
        json::Document document;
        if (!nift_json::parse(lock_text, document, error) || !document.is_object() ||
            !document.has("dependencies") || !document["dependencies"].is_object())
            return fallback_full();
        struct DotnetEntry { std::string text; std::vector<std::string> deps; };
        std::map<std::string, DotnetEntry> packages;
        for (const auto& framework : document["dependencies"].object) {
            if (!framework.second.is_object()) continue;
            for (const auto& pkg : framework.second.object) {
                DotnetEntry entry; entry.text = pkg.second.dump();
                if (pkg.second.is_object() && pkg.second.has("dependencies") &&
                    pkg.second["dependencies"].is_object())
                    for (const auto& dep : pkg.second["dependencies"].object) entry.deps.push_back(dep.first);
                packages[pkg.first] = std::move(entry);
            }
        }
        std::set<std::string> pending(seeds.begin(), seeds.end());
        std::set<std::string> selected;
        while (!pending.empty()) {
            const std::string name = *pending.begin();
            pending.erase(pending.begin());
            auto found = packages.find(name);
            if (found == packages.end()) continue;
            selected.insert(name);
            for (const auto& dep : found->second.deps)
                if (!selected.count(dep)) pending.insert(dep);
        }
        if (selected.empty()) return fallback_full();
        std::map<std::string, std::string> entries;
        for (const auto& name : selected) entries[name] = packages[name].text;
        return finish_slice("nift-lockfile-slice-v2-dotnet", entries);
    }

    // Maven pom dependency element slice.
    if (filename == "pom.xml") {
        const std::string& text = lock_text;
        std::map<std::string, std::string> entries;
        std::size_t pos = 0;
        std::regex id_re(R"(<artifactId>\s*([^<]+?)\s*</artifactId>)");
        while ((pos = text.find("<dependency>", pos)) != std::string::npos) {
            const std::size_t end = text.find("</dependency>", pos);
            if (end == std::string::npos) break;
            const std::string block = text.substr(pos, end + 13 - pos);
            std::smatch match;
            if (std::regex_search(block, match, id_re)) {
                const std::string artifact = lockfile_trim(match[1].str());
                if (lockfile_seed_matches(seeds, artifact))
                    entries[artifact] = block;
            }
            pos = end + 13;
        }
        if (entries.empty()) return fallback_full();
        return finish_slice("nift-lockfile-slice-v2-maven", entries);
    }

    // Gradle lockfile lines.
    if (filename == "gradle.lockfile" || filename == "dependencies.lock" || filename == "gradle.lock") {
        if (seeds.empty()) return fallback_full();
        std::map<std::string, std::string> entries;
        for (const auto& line : lockfile_lines(lock_text)) {
            const std::string trimmed = lockfile_trim(line);
            if (trimmed.empty() || trimmed.front() == '#') continue;
            const std::size_t eq = trimmed.find('=');
            const std::string module = lockfile_trim(trimmed.substr(0, eq));
            if (module.empty()) continue;
            const std::size_t colon = module.rfind(':');
            const std::string artifact = colon == std::string::npos ? module : module.substr(0, colon);
            const std::size_t prev_colon = artifact.rfind(':');
            const std::string group_artifact = prev_colon == std::string::npos
                ? artifact : artifact.substr(0, prev_colon + 1) + (colon == std::string::npos ? artifact : module.substr(prev_colon + 1, colon - prev_colon - 1));
            (void)group_artifact;
            if (lockfile_seed_matches(seeds, module) || lockfile_seed_matches(seeds, artifact) ||
                lockfile_seed_matches(seeds, module.substr(0, colon == std::string::npos ? module.size() : colon)))
                entries[trimmed] = trimmed;
        }
        if (entries.empty()) return fallback_full();
        return finish_slice("nift-lockfile-slice-v2-gradle", entries);
    }

    return fallback_full();
}
} // namespace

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
        if (def.required) deps.field("required", "1");
        if (!def.expect_pattern.empty()) deps.field("expect", def.expect_pattern);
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
        InputSnapshotPtr ref_snapshot;
        {
            const std::string cache_key = make_cache_key({"toolchain-scan", ref});
            std::lock_guard<std::mutex> guard(input_cache_mutex_);
            const auto cached = input_scan_cache_.find(cache_key);
            if (cached != input_scan_cache_.end()) ref_snapshot = cached->second;
        }
        if ((!ref_snapshot || (ref_snapshot->entries.empty() && !def.inputs.empty())) &&
            !def.inputs.empty()) {
            std::map<std::string, InputEntry> ref_inputs;
            std::string input_error;
            if (!collect_inputs(root_, input_task, ref_inputs, input_error,
                                cache_.root(), &file_hash_cache_)) {
                error = "cannot fingerprint toolchain '" + ref + "': " + input_error;
                return false;
            }
            ref_snapshot = make_input_snapshot(std::move(ref_inputs));
            std::lock_guard<std::mutex> guard(input_cache_mutex_);
            input_scan_cache_[make_cache_key({"toolchain-scan", ref})] = ref_snapshot;
        }
        static const std::map<std::string, InputEntry> empty_ref_inputs;
        const auto& ref_inputs = ref_snapshot ? ref_snapshot->entries : empty_ref_inputs;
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
            error = (def.required ? "required toolchain '" : "toolchain probe '") + ref +
                    "' failed: command unavailable or returned non-zero";
            return false;
        }
        if (!def.expect_pattern.empty()) {
            bool matched = false;
            try {
                const std::regex pattern(def.expect_pattern);
                matched = std::regex_search(outcome.output, pattern);
            } catch (const std::regex_error&) {
                error = "toolchain '" + ref + "' has an invalid expect pattern";
                return false;
            }
            if (!matched) {
                error = "toolchain '" + ref + "' output did not match expected pattern '" +
                        def.expect_pattern + "'";
                return false;
            }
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
        std::string cache_key = encoded_component("task-input-scan");
        for (const auto& pattern : task.inputs) cache_key += encoded_component(pattern);
        bool cache_hit = false;
        {
            std::lock_guard<std::mutex> guard(input_cache_mutex_);
            const auto found = input_scan_cache_.find(cache_key);
            if (found != input_scan_cache_.end()) {
                fp.input_snapshot = found->second;
                cache_hit = true;
            }
        }
        if (!cache_hit) {
            std::map<std::string, InputEntry> scanned;
            if (!collect_inputs(root_, task, scanned, error, cache_.root(),
                                &file_hash_cache_, &input_pattern_cache_))
                return false;
            auto snapshot = make_input_snapshot(std::move(scanned));
            {
                std::lock_guard<std::mutex> guard(input_cache_mutex_);
                input_scan_cache_[cache_key] = snapshot;
            }
            fp.input_snapshot = std::move(snapshot);
        }
    }
    if (task.dependency_mode == "observed" && !previous.observed_inputs.empty()) {
        auto merged = std::make_shared<InputSnapshot>();
        if (fp.input_snapshot) merged->entries = fp.input_snapshot->entries;
        for (const auto& observed_path : previous.observed_inputs) {
            std::string normalized;
            if (!normalize_relative_pattern(observed_path, normalized) ||
                normalized != observed_path || is_private_task_path(observed_path))
                continue;
            TaskDefinition observed_task;
            observed_task.inputs = {observed_path};
            std::map<std::string, InputEntry> observed_entries;
            std::string observed_error;
            if (!collect_inputs(root_, observed_task, observed_entries, observed_error,
                                cache_.root(), &file_hash_cache_)) {
                error = "cannot fingerprint observed input '" + observed_path + "': " +
                        observed_error;
                return false;
            }
            if (observed_entries.empty()) {
                InputEntry missing;
                missing.type = "missing";
                fp.observed_inputs[observed_path] = missing;
                merged->entries[observed_path] = missing;
            } else {
                for (const auto& item : observed_entries) {
                    fp.observed_inputs[item.first] = item.second;
                    merged->entries[item.first] = item.second;
                }
            }
        }
        fp.input_snapshot = make_input_snapshot(std::move(merged->entries));
    }
    fp.hashed_bytes = fp.input_snapshot ? fp.input_snapshot->hashed_bytes : 0;
    for (const auto& lockfile : task.lockfile_inputs) {
        const fs::path project_dir = root_ / (task.project_path.empty() ? std::string()
                                                                        : task.project_path);
        std::string cache_key = make_cache_key({"lockfile-slice", lockfile, task.project_id,
                                                task.project_path,
                                                file_metadata_signature(root_ / lockfile)});
        for (const char* manifest : {"package.json", "Cargo.toml", "pyproject.toml"}) {
            cache_key += make_cache_key({manifest,
                file_metadata_signature(project_dir / manifest)});
        }
        std::string cached_digest;
        bool cache_hit = false;
        {
            std::lock_guard<std::mutex> guard(lockfile_cache_mutex_);
            const auto found = lockfile_digest_cache_.find(cache_key);
            if (found != lockfile_digest_cache_.end()) {
                cached_digest = found->second;
                cache_hit = true;
            }
        }
        if (cache_hit) {
            fp.lockfile_hashes[lockfile] = cached_digest;
            continue;
        }
        std::string lockfile_error;
        const std::string digest = lockfile_slice_digest(root_, config_, task, lockfile,
                                                         lockfile_error);
        if (!lockfile_error.empty()) {
            error = lockfile_error;
            return false;
        }
        {
            std::lock_guard<std::mutex> guard(lockfile_cache_mutex_);
            lockfile_digest_cache_[cache_key] = digest;
        }
        fp.lockfile_hashes[lockfile] = digest;
    }
    auto external_digest = [&](const std::string& ref, const ExternalInputDefinition& def,
                               const fs::path& external_root,
                               const std::map<std::string, InputEntry>& entries) {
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
        return ext.hex();
    };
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
        std::map<std::string, InputEntry> manifest_entries;
        bool has_manifest = false;
        if (!def.manifest.empty()) {
            std::string manifest_path = def.manifest;
            for (;;) {
                const std::size_t begin = manifest_path.find("${");
                if (begin == std::string::npos) break;
                const std::size_t close = manifest_path.find('}', begin + 2);
                if (close == std::string::npos) {
                    error = "external input manifest '" + def.manifest + "' has an unterminated environment reference";
                    return false;
                }
                const std::string name = manifest_path.substr(begin + 2, close - begin - 2);
                const char* value = std::getenv(name.c_str());
                if (value == nullptr) {
                    error = "external input manifest references unset environment variable '" + name + "'";
                    return false;
                }
                manifest_path.replace(begin, close - begin + 1, value);
            }
            fs::path manifest_file(manifest_path);
            if (manifest_file.is_relative()) manifest_file = root_ / manifest_file;
            manifest_file = manifest_file.lexically_normal();
            json::Document manifest_doc;
            std::string manifest_error;
            if (!load_json_file(manifest_file, manifest_doc, manifest_error) ||
                !manifest_doc.is_object()) {
                error = "cannot read external input manifest '" + def.manifest + "'" +
                        (manifest_error.empty() ? "" : ": " + manifest_error);
                return false;
            }
            if (!manifest_doc.has("schema") || !manifest_doc["schema"].is_string() ||
                manifest_doc["schema"].string != "nift-external-manifest-v1") {
                error = "external input manifest '" + def.manifest + "' has an unsupported schema";
                return false;
            }
            if (!manifest_doc.has("entries") || !manifest_doc["entries"].is_array()) {
                error = "external input manifest '" + def.manifest + "' is missing entries";
                return false;
            }
            for (const auto& item : manifest_doc["entries"].array) {
                if (!item.is_object() || !item.has("path") || !item["path"].is_string() ||
                    !item.has("type") || !item["type"].is_string()) {
                    error = "external input manifest contains an invalid entry";
                    return false;
                }
                InputEntry entry;
                const std::string raw_path = item["path"].string;
                std::string normalized;
                if (!normalize_relative_pattern(raw_path, normalized) ||
                    normalized != raw_path || is_private_task_path(raw_path) ||
                    raw_path.find(".nift-task-restore-") != std::string::npos) {
                    error = "external input manifest contains an unsafe path: " + raw_path;
                    return false;
                }
                if (manifest_entries.count(raw_path)) {
                    error = "external input manifest contains a duplicate path: " + raw_path;
                    return false;
                }
                entry.type = item["type"].string;
                if (item.has("mode")) {
                    if (!state_integer_in_range(item["mode"], 0.0, 0777.0)) {
                        error = "external input manifest contains an invalid mode";
                        return false;
                    }
                    entry.mode = static_cast<unsigned>(item["mode"].num);
                }
                if (entry.type == "file") {
                    if (!item.has("size") || !state_integer_in_range(
                            item["size"], 0.0,
                            static_cast<double>(std::numeric_limits<std::uint64_t>::max())) ||
                        !item.has("sha256") || !item["sha256"].is_string() ||
                        item["sha256"].string.size() != 64) {
                        error = "external input manifest contains an invalid file entry";
                        return false;
                    }
                    entry.size = static_cast<std::uint64_t>(item["size"].num);
                    entry.sha256 = item["sha256"].string;
                } else if (entry.type == "symlink") {
                    if (!item.has("link") || !item["link"].is_string() ||
                        item["link"].string.empty()) {
                        error = "external input manifest contains an invalid symlink entry";
                        return false;
                    }
                    entry.link_target = item["link"].string;
                    if (item.has("sha256")) {
                        if (!item["sha256"].is_string() ||
                            !valid_sha256_text(item["sha256"].string)) {
                            error = "external input manifest contains an invalid symlink digest";
                            return false;
                        }
                        entry.sha256 = item["sha256"].string;
                    }
                } else if (entry.type != "directory") {
                    error = "external input manifest contains an unknown entry type";
                    return false;
                }
                manifest_entries[raw_path] = std::move(entry);
            }
            DigestWriter manifest_digest("nift-external-manifest-v1");
            for (const auto& item : manifest_entries) {
                manifest_digest.field("path", item.first);
                manifest_digest.field("type", item.second.type);
                manifest_digest.field_u64("mode", item.second.mode);
                if (item.second.type == "file") {
                    manifest_digest.field_u64("size", item.second.size);
                    manifest_digest.field("sha256", item.second.sha256);
                } else if (item.second.type == "symlink") {
                    manifest_digest.field("link", item.second.link_target);
                    if (!item.second.sha256.empty())
                        manifest_digest.field("sha256", item.second.sha256);
                }
            }
            const std::string computed_manifest_digest = manifest_digest.hex();
            if (!manifest_doc.has("digest") || !manifest_doc["digest"].is_string() ||
                manifest_doc["digest"].string != computed_manifest_digest) {
                error = "external input manifest '" + def.manifest +
                        "' digest mismatch or missing";
                return false;
            }
            has_manifest = true;
        }
        if (has_manifest && def.manifest_trust == "declared") {
            fp.external_hashes[ref] = external_digest(ref, def, external_root,
                                                      manifest_entries);
            continue;
        }
        if (!fs::exists(external_root, ec)) {
            if (def.allow_missing) {
                fp.external_hashes[ref] = sha256_text("external-missing:" + ref);
                continue;
            }
            error = "external input '" + ref + "' path does not exist";
            return false;
        }
        std::string scan_key = make_cache_key({"external-scan", ref, external_root.generic_string()});
        for (const auto& pattern : def.inputs) scan_key += encoded_component(pattern);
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
        const std::string current_digest = external_digest(ref, def, external_root, entries);
        if (has_manifest) {
            const std::string manifest_digest = external_digest(ref, def, external_root,
                                                                manifest_entries);
            if (manifest_digest != current_digest) {
                error = "external input manifest '" + def.manifest +
                        "' does not match the current external tree or environment";
                return false;
            }
        }
        fp.external_hashes[ref] = current_digest;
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
        if (task.dependency_mode != "declared")
            config.field("dependencyMode", task.dependency_mode);
        if (!task.lockfile_inputs.empty()) {
            for (const auto& lockfile : task.lockfile_inputs)
                config.field("lockfileInput", lockfile);
        }
        for (const auto& service : task.services) {
            const int generation = watch_service_generation(root_, service);
            if (generation > 0)
                config.field("serviceGeneration:" + service, std::to_string(generation));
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
    for (const auto& item : fp.lockfile_hashes)
        key_digest.field("lockfile:" + item.first, item.second);
    for (const auto& item : fp.dependencies) key_digest.field("dep:" + item.first, item.second);
    for (const auto& item : fp.content_dependencies)
        key_digest.field("depContent:" + item.first, item.second);
    if (fp.input_snapshot && !fp.input_snapshot->key_bytes.empty()) {
        // Preserve the exact legacy cache key for small input sets. Large
        // input sets use a collision-resistant digest of the exact serialized
        // input fields so fingerprint aggregation scales with unique input
        // sets instead of copying/hashing every file's metadata per task.
        // Legacy executables cannot produce this field label, so their cache
        // entries simply miss rather than false-hit.
        if (fp.input_snapshot->key_bytes.size() > 2048) {
            key_digest.field("inputSetDigest", fp.input_snapshot->key_digest);
        } else {
            key_digest.update(fp.input_snapshot->key_bytes.data(),
                              fp.input_snapshot->key_bytes.size());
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
    const bool strict_dependency_mode = task.dependency_mode == "strict";
    const bool observed_dependency_mode = task.dependency_mode == "observed";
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

    std::vector<std::string> secret_values;
    auto elapsed = [&]() { return elapsed_ms(node_start); };
    auto finish_failure = [&](const std::string& message, int code, const std::string& status) {
        out.report.status = status;
        out.report.success = false;
        out.report.exit_code = code > 0 ? code : 1;
        out.report.error = redact_secrets_copy(message, secret_values);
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

    if (task.aggregate_only) {
        TaskState empty_state;
        Fingerprint aggregate_fp;
        std::string aggregate_error;
        if (!compute_fingerprint(node, empty_state, false, out.report, aggregate_fp,
                                 aggregate_error))
            return finish_failure(aggregate_error, 1, "failed");
        out.report.status = "executed";
        out.report.action = "aggregate";
        out.report.source = "graph";
        out.report.duration_ms = elapsed();
        out.report.success = true;
        out.report.exit_code = 0;
        out.success = true;
        out.result_fingerprint = result_fingerprint_from_outputs(aggregate_fp.key, {});
        out.content_fingerprint = content_fingerprint_from_outputs({});
        return out;
    }

    if (task.persistent) {
        out.report.persistent = true;
        if (options_.dry_run) {
            out.report.status = "would-start-service";
            out.report.action = "start-service";
            out.report.source = "prediction";
            out.report.duration_ms = elapsed();
            out.report.success = true;
            out.report.exit_code = 0;
            out.success = true;
            out.result_fingerprint = "service:" + node.name;
            out.content_fingerprint = "service:" + node.name;
            return out;
        }
        fs::path working_directory = root_;
        if (!task.cwd.empty()) working_directory = root_ / task.cwd;
        std::error_code cwd_ec;
        if (!fs::exists(working_directory, cwd_ec) ||
            !fs::is_directory(working_directory, cwd_ec))
            return finish_failure("task working directory does not exist: " +
                                  (task.cwd.empty() ? std::string(".") : task.cwd), 1, "failed");
        if (!filesystem::path_within(root_, working_directory))
            return finish_failure("task working directory escapes the project: " + task.cwd,
                                  1, "failed");
        std::string service_command;
        std::vector<std::string> effective_args = task.args;
        effective_args.insert(effective_args.end(), node.forwarded.begin(), node.forwarded.end());
        if (task.is_script()) {
#ifdef _WIN32
            return finish_failure("persistent services are not implemented on Windows in this candidate", 1, "failed");
#else
            const fs::path script_path = root_ / task.script;
            service_command = task_shell_quote(self_executable_.empty() ? "nift" : self_executable_) +
                              " " + task_shell_quote(script_path.lexically_normal().generic_string());
            for (const auto& arg : effective_args)
                service_command += " " + task_shell_quote(arg);
#endif
        } else {
            service_command = task.command;
            ProcessSpec argument_spec;
            bool positional = false;
            std::string argument_error;
            if (!append_command_arguments(node.name, service_command, effective_args,
                                          argument_spec, positional, argument_error))
                return finish_failure(argument_error, 1, "failed");
            if (positional)
                return finish_failure("cannot forward arguments to a complex persistent service command",
                                      1, "failed");
        }
        ProcessSpec environment_spec;
        build_environment(task, environment_spec, secret_values);
        std::vector<std::string> final_stack_entries = outer_stack;
        final_stack_entries.push_back(identity);
        set_task_stack_environment(environment_spec.env, final_stack_entries);
        long long service_pid = 0;
        fs::path service_log;
        std::string service_error;
        const bool watch_mode = watch_services_enabled();
        DigestWriter service_fp("nift-watch-service-v1");
        service_fp.field("task", node.name);
        service_fp.field("command", service_command);
        service_fp.field("cwd", working_directory.lexically_normal().generic_string());
        service_fp.field("replaceEnv", environment_spec.replace_env ? "1" : "0");
        for (const auto& item : environment_spec.env)
            service_fp.field("env:" + item.first, item.second);
        const std::string service_fingerprint = service_fp.hex();
        const std::string registry_key = watch_service_key(root_, node.name);
        bool reused_service = false;
        int next_generation = 1;
        if (watch_mode) {
            bool restart_existing = false;
            long long old_pid = 0;
            long long terminate_pid = 0;
            bool old_alive = false;
            int old_exit = 0;
            bool policy_failure = false;
            std::string policy_message;
            {
                std::lock_guard<std::mutex> guard(watch_service_state().mutex);
                auto found = watch_service_state().records.find(registry_key);
                if (found != watch_service_state().records.end()) {
                    old_pid = found->second.pid;
                    next_generation = found->second.generation + 1;
#ifndef _WIN32
                    int status = 0;
                    const pid_t reaped = ::waitpid(static_cast<pid_t>(old_pid), &status, WNOHANG);
                    if (reaped == static_cast<pid_t>(old_pid)) {
                        old_alive = false;
                        old_exit = WIFEXITED(status) ? WEXITSTATUS(status)
                                   : (WIFSIGNALED(status) ? 128 + WTERMSIG(status) : 1);
                    } else if (reaped == 0) {
                        old_alive = true;
                    } else {
                        old_alive = ::kill(static_cast<pid_t>(old_pid), 0) == 0;
                        old_exit = old_alive ? 0 : 1;
                    }
#endif
                    if (old_alive && found->second.fingerprint == service_fingerprint) {
                        reused_service = true;
                        service_pid = found->second.pid;
                        service_log = found->second.log_path;
                    } else {
                        if (task.restart_policy == "never" && !old_alive) {
                            policy_failure = true;
                            policy_message = "persistent service '" + node.name +
                                "' exited with status " + std::to_string(old_exit) +
                                " and restart policy is never";
                        } else if (task.restart_policy == "on-failure" && !old_alive &&
                                   old_exit == 0 && found->second.fingerprint == service_fingerprint) {
                            policy_failure = true;
                            policy_message = "persistent service '" + node.name +
                                "' exited with status 0; restart policy is on-failure";
                        } else {
                            if (old_alive) terminate_pid = old_pid;
                            watch_service_state().records.erase(found);
                            restart_existing = true;
                        }
                    }
                }
            }
            if (policy_failure) return finish_failure(policy_message, 1, "failed");
            if (terminate_pid > 0) terminate_watch_service_process(terminate_pid);
            if (reused_service) {
                ServiceHandle handle;
                handle.task = node.name;
                handle.pid = service_pid;
                handle.log_path = service_log;
                handle.started_ms = elapsed_ms(Clock::now());
                std::lock_guard<std::mutex> services_guard(services_mutex_);
                services_.push_back(std::move(handle));
                out.report.service_pid = service_pid;
                out.report.service_log = service_log.lexically_relative(root_).generic_string();
            } else if (restart_existing && task.restart_delay_ms > 0) {
                if (!build_cancel::interruptible_sleep_ms(task.restart_delay_ms))
                    return finish_failure("task cancelled", build_cancel::exit_code(), "cancelled");
            }
        }
        if (!reused_service) {
            if (!start_service_process(node.name, service_command, working_directory,
                                       environment_spec.env, environment_spec.replace_env,
                                       service_pid, service_log, service_error))
                return finish_failure(service_error, 1, "failed");
            if (watch_mode) {
                std::lock_guard<std::mutex> guard(watch_service_state().mutex);
                WatchServiceRecord record;
                record.pid = service_pid;
                record.log_path = service_log;
                record.fingerprint = service_fingerprint;
                record.generation = next_generation;
                watch_service_state().records[registry_key] = std::move(record);
            }
            out.report.service_pid = service_pid;
            out.report.service_log = service_log.lexically_relative(root_).generic_string();
        }
        const Clock::time_point ready_start = Clock::now();
        auto service_healthy = [&]() -> bool {
            std::string failure;
            if (check_service_failures(failure)) return true;
            if (failure.find("'" + node.name + "'") != std::string::npos) {
                service_error = failure;
                return false;
            }
            return true;
        };
        if (task.readiness_command.empty()) {
            if (!build_cancel::interruptible_sleep_ms(50)) {
                stop_service_for_pid(service_pid);
                return finish_failure("task cancelled", build_cancel::exit_code(), "cancelled");
            }
            if (!service_healthy()) {
                stop_service_for_pid(service_pid);
                return finish_failure(service_error + " (log: " + out.report.service_log + ")",
                                      1, "failed");
            }
        } else {
            const long long deadline_ms = static_cast<long long>(task.readiness_timeout_seconds) * 1000;
            bool ready = false;
            for (;;) {
                if (is_cancelled()) {
                    stop_service_for_pid(service_pid);
                    return finish_failure("task cancelled", build_cancel::exit_code(), "cancelled");
                }
                if (!service_healthy()) {
                    stop_service_for_pid(service_pid);
                    return finish_failure(service_error + " (log: " + out.report.service_log + ")",
                                          1, "failed");
                }
                ProcessSpec probe;
                probe.program = "/bin/sh";
                probe.args = {"-c", task.readiness_command};
                probe.cwd = working_directory;
                probe.env = environment_spec.env;
                probe.replace_env = environment_spec.replace_env;
                const ProcessResult probe_result = nift_run_process(probe, true, false);
                if (probe_result.launched && probe_result.exit_code == 0) {
                    ready = true;
                    break;
                }
                if (elapsed_ms(ready_start) >= deadline_ms) break;
                if (!build_cancel::interruptible_sleep_ms(task.readiness_interval_ms)) {
                    stop_service_for_pid(service_pid);
                    return finish_failure("task cancelled", build_cancel::exit_code(), "cancelled");
                }
            }
            if (!ready) {
                stop_service_for_pid(service_pid);
                return finish_failure("persistent service '" + node.name +
                                      "' readiness check timed out after " +
                                      std::to_string(task.readiness_timeout_seconds) +
                                      "s (log: " + out.report.service_log + ")", 1, "failed");
            }
        }
        out.report.readiness_ms = elapsed_ms(ready_start);
        out.report.status = "service-ready";
        out.report.action = "start-service";
        out.report.source = "service";
        out.report.duration_ms = elapsed();
        out.report.success = true;
        out.report.exit_code = 0;
        out.success = true;
        out.result_fingerprint = "service:" + node.name;
        out.content_fingerprint = "service:" + node.name;
        return out;
    }

    {
        std::string service_error;
        if (!check_service_failures(service_error))
            return finish_failure(service_error, 1, "failed");
    }

    TaskState previous_state;
    bool has_previous = false;
    std::string state_error;
    if (!load_task_state(root_, node.name, previous_state, has_previous, state_error)) {
        diagnostic("ignoring invalid task state for '" + node.name + "': " + state_error);
        has_previous = false;
    }
    if (observed_dependency_mode) {
        std::vector<std::string> contract_inputs, contract_outputs;
        if (load_observed_contract(root_, node.name, contract_inputs, contract_outputs)) {
            previous_state.observed_inputs = std::move(contract_inputs);
            previous_state.observed_outputs = std::move(contract_outputs);
        }
    }

    Fingerprint fp;
    std::string fingerprint_error;
    if (!compute_fingerprint(node, previous_state, has_previous, out.report, fp, fingerprint_error))
        return finish_failure(fingerprint_error, 1, "failed");
    if (is_cancelled())
        return finish_failure("task cancelled", build_cancel::exit_code(), "cancelled");

    const bool incremental_eligible = !strict_dependency_mode &&
        (task.cache || !task.outputs.empty() || !task.inputs.empty());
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
            } else if (runtime_.remote.configured && runtime_.remote.sign_required && remote_) {
                if (!remote_->verify_manifest_signature(manifest, validation_error)) {
                    error = "local cache manifest provenance rejected: " + validation_error;
                    valid = false;
                }
            }
        }
        return valid;
    };

    const bool cache_lookup = task.cache && cache_enabled_ && !options_.force &&
                              runtime_.local_read && !strict_dependency_mode;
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
    bool use_cache = task.cache && cache_enabled_ && !strict_dependency_mode;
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
        state.lockfile_hashes = fp.lockfile_hashes;
        state.dependencies = fp.dependencies;
        state.content_dependencies = fp.content_dependencies;
        state.inputs = fp.input_snapshot ? fp.input_snapshot->entries
                                         : std::map<std::string, InputEntry>{};
        state.observed_inputs = previous_state.observed_inputs;
        state.observed_outputs = previous_state.observed_outputs;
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

    bool remote_manifest_rejected = false;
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
                remote_manifest_rejected = true;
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
                std::vector<std::pair<std::string, std::uint64_t>> missing_objects;
                std::unordered_map<std::string, std::uint64_t> missing_object_sizes;
                missing_object_sizes.reserve(remote_manifest.outputs.size());
                for (const auto& entry : remote_manifest.outputs) {
                    if (entry.type != "file") continue;
                    if (runtime_.local_write) {
                        std::string object_error;
                        if (cache_.verify_object(entry.sha256, entry.size, nullptr, object_error))
                            continue;
                    }
                    const auto known = missing_object_sizes.find(entry.sha256);
                    if (known != missing_object_sizes.end()) {
                        if (known->second != entry.size) {
                            download_ok = false;
                            download_error = "remote cache manifest lists conflicting sizes for object " +
                                             entry.sha256;
                            break;
                        }
                        continue;
                    }
                    missing_object_sizes.emplace(entry.sha256, entry.size);
                    missing_objects.emplace_back(entry.sha256, entry.size);
                }
                if (download_ok && !missing_objects.empty()) {
                    if (!remote_->get_objects_pack_to_cache(missing_objects, *restore_cache,
                                                            download_error, &downloaded_total))
                        download_ok = false;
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
                    remote_manifest_rejected = true;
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
    std::string distributed_command;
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
#ifndef _WIN32
        distributed_command = task_shell_quote("nift") + " " + task_shell_quote(task.script);
        for (const auto& arg : effective_args)
            distributed_command += " " + task_shell_quote(arg);
#endif
    } else {
        std::string command = task.command;
        bool positional = false;
        if (!append_command_arguments(node.name, command, effective_args, spec, positional,
                                      execution_error))
            return finish_failure(execution_error, 1, "failed");
        distributed_command = command;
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
    build_environment(task, spec, secret_values);
    std::vector<std::string> final_stack_entries = outer_stack;
    final_stack_entries.push_back(identity);
    set_task_stack_environment(spec.env, final_stack_entries);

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
    ProcessResult result;
    bool distributed_executed = false;
    if (options_.distributed) {
        bool secret_dependency = !task.env_secret.empty();
        if (!secret_dependency) {
            for (const auto& name : config_.task_env_secrets) {
                if (task.env.count(name) || std::find(task.env_inputs.begin(),
                                                      task.env_inputs.end(), name) !=
                                              task.env_inputs.end()) {
                    secret_dependency = true;
                    break;
                }
            }
        }
        if (!task.distributed_allowed) {
            diagnostic("task '" + node.name + "' disables distributed execution; executing locally");
            out.report.reasons.push_back(Reason{"distributed-disabled", {}, {}, {}});
        } else if (task.dependency_mode != "declared") {
            diagnostic("task '" + node.name + "' uses dependencyMode '" + task.dependency_mode +
                       "'; executing locally for filesystem auditing");
            out.report.reasons.push_back(Reason{"distributed-local-dependency-mode", {}, {}, {}});
        } else if (secret_dependency) {
            diagnostic("task '" + node.name +
                       "' uses secret environment variables; executing locally instead of distributed execution");
            out.report.reasons.push_back(Reason{"distributed-local-secret", {}, {}, {}});
        } else {
        std::string coordinator_url = options_.coordinator_url.empty()
            ? config_.task_coordinator_url : options_.coordinator_url;
        if (coordinator_url.empty()) {
            return finish_failure("distributed execution requires --coordinator URL or task-coordinator-url", 1, "failed");
        }
        CoordinatorSettings settings;
        settings.url = coordinator_url;
        settings.token_env = options_.coordinator_token_env.empty()
            ? config_.task_coordinator_token_env : options_.coordinator_token_env;
        settings.project = options_.coordinator_project.empty()
            ? config_.task_coordinator_project : options_.coordinator_project;
        settings.timeout_seconds = options_.distributed_timeout_seconds > 0
            ? options_.distributed_timeout_seconds : config_.task_coordinator_timeout_seconds;
        settings.poll_ms = options_.distributed_poll_ms > 0
            ? options_.distributed_poll_ms : config_.task_coordinator_poll_ms;
        settings.temp_dir = log_dir;
        DistributedJobRequest job_request;
        job_request.task_name = node.name;
        job_request.cache_key = fp.key;
        job_request.command = distributed_command;
        job_request.cwd = task.cwd;
        job_request.platform = fp.platform;
        job_request.output_patterns = task.outputs;
        job_request.min_cpus = task.resources.cpu;
        job_request.min_memory_mb = task.resources.memory_mb;
        job_request.named_resources = task.resources.named;
        job_request.capabilities = task.capabilities;
        job_request.max_attempts = 3;
        job_request.task_timeout_seconds = 300;
        // Downstream critical-path depth informs coordinator priority ordering.
        std::set<std::string> visiting;
        std::map<std::string, int> depth_memo;
        std::function<int(const std::string&)> downstream_depth = [&](const std::string& name) -> int {
            auto memo = depth_memo.find(name);
            if (memo != depth_memo.end()) return memo->second;
            if (!visiting.insert(name).second) return 0;
            int depth = 0;
            auto found = graph.index.find(name);
            if (found != graph.index.end()) {
                const auto& gnode = graph.nodes[static_cast<std::size_t>(found->second)];
                for (const auto& dependent : gnode.dependents)
                    depth = std::max(depth, 1 + downstream_depth(dependent));
            }
            visiting.erase(name);
            depth_memo[name] = depth;
            return depth;
        };
        job_request.critical_path = downstream_depth(node.name);
        const long long combined_priority =
            static_cast<long long>(task.priority) * 100000 + job_request.critical_path;
        job_request.priority = static_cast<int>(
            std::max(-1000000000LL, std::min(1000000000LL, combined_priority)));
        if (options_.distributed_source || config_.task_coordinator_source) {
            std::string tar_path;
            if (!nift_find_executable("tar", tar_path)) tar_path = "tar";
            const fs::path archive = log_dir / ("source-" + std::to_string(pid_token) + "-" +
                                                std::to_string(temp_id) + ".tar");
            ProcessSpec tar_spec;
            tar_spec.program = tar_path;
            tar_spec.cwd = root_;
            tar_spec.args = {"-cf", archive.string(), "-C", root_.string(),
                             "--exclude=./.git", "--exclude=.git",
                             "--exclude=./.nift/tasks", "--exclude=.nift/tasks",
                             "--exclude=./.nift/task-cache", "--exclude=.nift/task-cache",
                             "--exclude=./.nift/work", "--exclude=.nift/work", "."};
            const ProcessResult archived = nift_run_process(tar_spec, true, false, 1024 * 1024);
            if (!archived.launched || archived.exit_code != 0) {
                std::error_code ignored_ec;
                fs::remove(archive, ignored_ec);
                return finish_failure("cannot create distributed source archive", 1, "failed");
            }
            const auto source_hash = nift::crypto::sha256_file(archive);
            if (!source_hash.ok()) {
                std::error_code ignored_ec;
                fs::remove(archive, ignored_ec);
                return finish_failure("cannot hash distributed source archive", 1, "failed");
            }
            const std::string source_digest = nift::crypto::sha256_hex(source_hash.digest);
            std::string upload_error;
            if (!coordinator_upload_artifact(settings, source_digest, archive, upload_error)) {
                std::error_code ignored_ec;
                fs::remove(archive, ignored_ec);
                diagnostic("distributed source upload failed for '" + node.name +
                           "': " + upload_error + "; falling back to local execution");
                out.report.reasons.push_back(
                    Reason{"distributed-fallback", {}, {}, upload_error});
                job_request.source_artifact.clear();
                job_request.source_revision.clear();
            } else {
                job_request.source_artifact = source_digest;
                job_request.source_revision = "sha256:" + source_digest;
                job_request.source_size = source_hash.size;
                std::error_code ignored_ec;
                fs::remove(archive, ignored_ec);
            }
        } else {
            job_request.source_revision = local_git_source_revision(root_);
        }
        std::set<std::string> secret_names;
        for (const auto& name : config_.task_env_secrets) secret_names.insert(name);
        for (const auto& name : task.env_secret) secret_names.insert(name);
        std::map<std::string, std::string> job_env;
        for (const auto& item : task.env)
            if (!secret_names.count(item.first)) job_env[item.first] = item.second;
        for (const auto& name : task.env_inputs) {
            if (secret_names.count(name)) continue;
            const auto declared = task.env.find(name);
            if (declared != task.env.end()) job_env[name] = declared->second;
            else if (const char* value = std::getenv(name.c_str())) job_env[name] = value;
        }
        std::vector<std::string> propagated = config_.task_env_allow;
        propagated.insert(propagated.end(), task.env_allow.begin(), task.env_allow.end());
        propagated.insert(propagated.end(), config_.task_env_passthrough.begin(),
                          config_.task_env_passthrough.end());
        propagated.insert(propagated.end(), task.env_pass_through.begin(),
                          task.env_pass_through.end());
        for (const auto& name : propagated) {
            if (secret_names.count(name) || job_env.count(name)) continue;
            if (const char* value = std::getenv(name.c_str())) job_env[name] = value;
        }
        const std::string env_mode = task.env_mode.empty()
            ? config_.task_env_mode : task.env_mode;
        job_request.env = job_env;
        job_request.env_mode = env_mode;
        DistributedJobResult job_result;
        std::string distributed_error;
        const bool accepted = coordinator_submit_and_wait(
            settings, job_request, job_result, distributed_error, cancelled_cb);
        if (is_cancelled()) {
            remove_task_state(root_, node.name);
            return finish_failure("task cancelled", build_cancel::exit_code(), "cancelled");
        }
        if (!accepted) {
            diagnostic("distributed execution unavailable for '" + node.name +
                       "': " + distributed_error + "; falling back to local execution");
            out.report.reasons.push_back(Reason{"distributed-fallback", {}, {}, distributed_error});
        } else {
            out.report.distributed_worker = job_result.worker;
            if (!job_result.success) {
                filesystem::write_file(stdout_path.string(), job_result.stdout_log);
                filesystem::write_file(stderr_path.string(), job_result.stderr_log);
                result.launched = true;
                result.exit_code = job_result.exit_code > 0 ? job_result.exit_code : 1;
                result.error = job_result.error;
                distributed_executed = true;
            } else {
                CacheManifest manifest;
                manifest.key = fp.key;
                manifest.task = node.name;
                manifest.platform = fp.platform;
                manifest.command_sha = fp.command_sha.empty() ? fp.script_sha : fp.command_sha;
                manifest.config_sha = fp.config_sha;
                manifest.original_duration_ms = 0;
                manifest.exit_code = 0;
                bool outputs_valid = true;
                std::string outputs_error;
                for (const auto& remote_entry : job_result.outputs) {
                    OutputEntry entry;
                    entry.path = remote_entry.path;
                    entry.type = remote_entry.type;
                    std::string normalized;
                    if (!normalize_relative_pattern(entry.path, normalized) ||
                        normalized != entry.path || is_private_task_path(entry.path) ||
                        entry.path.find(".nift-task-restore-") != std::string::npos) {
                        outputs_valid = false;
                        outputs_error = "unsafe output path from distributed worker: " + entry.path;
                        break;
                    }
                    if (entry.type == "file") {
                        if (remote_entry.sha256.size() != 64) {
                            outputs_valid = false;
                            outputs_error = "invalid artifact digest from distributed worker";
                            break;
                        }
                        entry.sha256 = remote_entry.sha256;
                        entry.size = remote_entry.size;
                        entry.mode = remote_entry.mode;
                    } else if (entry.type == "symlink") {
                        entry.link_target = remote_entry.link;
                        entry.link_directory = remote_entry.link_directory;
                    } else if (entry.type != "directory") {
                        outputs_valid = false;
                        outputs_error = "unknown output type from distributed worker";
                        break;
                    }
                    manifest.outputs.push_back(std::move(entry));
                }
                manifest.outputless = manifest.outputs.empty();
                if (outputs_valid && !validate_manifest_outputs(task, manifest, outputs_error))
                    outputs_valid = false;
                bool restored_ok = false;
                std::uint64_t downloaded_bytes = 0;
                if (outputs_valid) {
                    std::unique_ptr<TaskCache> temp_cache;
                    fs::path temp_root;
                    TaskCache* target = &cache_;
                    if (!runtime_.local_write) {
                        const unsigned long long pid_token2 =
#ifdef _WIN32
                            static_cast<unsigned long long>(GetCurrentProcessId());
#else
                            static_cast<unsigned long long>(getpid());
#endif
                        const auto id2 = runner_temp_counter.fetch_add(1, std::memory_order_relaxed);
                        temp_root = root_ / ".nift" / "tasks" /
                            ("dist-tmp-" + std::to_string(pid_token2) + "-" + std::to_string(id2));
                        temp_cache.reset(new TaskCache(temp_root, false, cache_.namespace_id(), 0));
                        target = temp_cache.get();
                    }
                    std::set<std::string> fetched;
                    bool fetch_ok = true;
                    for (const auto& entry : manifest.outputs) {
                        if (entry.type != "file" || !fetched.insert(entry.sha256).second) continue;
                        const fs::path artifact_temp = log_dir / ("dist-artifact-" +
                            entry.sha256.substr(0, 16) + "-" + std::to_string(pid_token) + "-" +
                            std::to_string(temp_id));
                        std::string artifact_error;
                        if (!coordinator_download_artifact(settings, entry.sha256, artifact_temp,
                                                           artifact_error)) {
                            fetch_ok = false;
                            outputs_error = artifact_error;
                            break;
                        }
                        const auto verified = nift::crypto::sha256_file(artifact_temp);
                        if (!verified.ok() || verified.size != entry.size ||
                            nift::crypto::sha256_hex(verified.digest) != entry.sha256) {
                            std::error_code ignored;
                            fs::remove(artifact_temp, ignored);
                            fetch_ok = false;
                            outputs_error = "distributed artifact failed integrity verification: " +
                                            entry.sha256;
                            break;
                        }
                        if (!target->install_verified_object(artifact_temp, entry.sha256,
                                                             entry.size, outputs_error)) {
                            std::error_code ignored;
                            fs::remove(artifact_temp, ignored);
                            fetch_ok = false;
                            break;
                        }
                        downloaded_bytes += entry.size;
                    }
                    if (fetch_ok) {
                        clear_input_caches();
                        std::uint64_t artifacts = 0, bytes_read = 0, bytes_written = 0;
                        std::string restore_error;
                        if (restore_outputs(root_, task, manifest, *target,
                                            has_previous ? previous_state.outputs
                                                         : std::vector<OutputEntry>{},
                                            artifacts, bytes_read, bytes_written,
                                            restore_error, cancelled_cb,
                                            config_.task_restore_workers)) {
                            out.report.artifacts_restored =
                                static_cast<long long>(artifacts);
                            out.report.bytes_downloaded +=
                                static_cast<long long>(downloaded_bytes);
                            out.report.distributed_worker = job_result.worker;
                            result.launched = true;
                            result.exit_code = 0;
                            std::error_code remove_ec2;
                            fs::remove(stdout_path, remove_ec2);
                            remove_ec2.clear();
                            fs::remove(stderr_path, remove_ec2);
                            filesystem::write_file(stdout_path.string(), job_result.stdout_log);
                            filesystem::write_file(stderr_path.string(), job_result.stderr_log);
                            distributed_executed = true;
                            restored_ok = true;
                        } else {
                            outputs_error = "distributed output restoration failed: " +
                                            restore_error;
                        }
                    }
                    if (temp_cache) {
                        std::error_code cleanup_ec;
                        fs::remove_all(temp_root, cleanup_ec);
                    }
                }
                if (!restored_ok) {
                    diagnostic("distributed result for '" + node.name +
                               "' could not be restored: " + outputs_error +
                               "; falling back to local execution");
                    out.report.reasons.push_back(
                        Reason{"distributed-fallback", {}, {}, outputs_error});
                }
            }
        }
        }
    }
    bool audit_active = false;
    bool audit_mechanism_unavailable = false;
    fs::path audit_log;
    if (!distributed_executed) {
        const bool audit_requested = options_.audit_inputs || options_.audit_outputs ||
                                     options_.infer_inputs || task.dependency_mode != "declared";
        if (audit_requested) {
#ifndef _WIN32
            std::string strace_path;
            if (nift_find_executable("strace", strace_path)) {
                const unsigned long long pid_token_audit =
                    static_cast<unsigned long long>(getpid());
                const auto temp_id_audit = runner_temp_counter.fetch_add(1, std::memory_order_relaxed);
                audit_log = log_dir / ("audit-" + std::to_string(pid_token_audit) + "-" +
                                       std::to_string(temp_id_audit) + ".log");
                ProcessSpec wrapped = spec;
                wrapped.program = strace_path;
                wrapped.args.clear();
                wrapped.args = {"-f", "-qq", "-e", "trace=%file", "-o",
                                audit_log.generic_string(), "--", spec.program};
                wrapped.args.insert(wrapped.args.end(), spec.args.begin(), spec.args.end());
                wrapped.raw_command_line.clear();
                spec = std::move(wrapped);
                audit_active = true;
            } else {
                audit_mechanism_unavailable = true;
                diagnostic("filesystem auditing requested but strace was not found; running without audit");
            }
#else
            audit_mechanism_unavailable = true;
            diagnostic("filesystem auditing is not implemented on Windows in this candidate; running without audit");
#endif
        }
        if (audit_requested && !audit_active &&
            (strict_dependency_mode || observed_dependency_mode)) {
            return finish_failure("dependencyMode '" + task.dependency_mode +
                                  "' requires filesystem dependency auditing, but the audit mechanism is unavailable",
                                  1, "failed");
        }
    }
    const Clock::time_point execute_start = Clock::now();
    if (!distributed_executed) {
        int attempts = 1;
#ifndef _WIN32
        spec.use_posix_spawn = true;
#endif
        result = nift_run_process(spec, false, false);
        while ((!result.launched || result.exit_code != 0) &&
               attempts <= task.retries && !is_cancelled() &&
               !build_cancel::requested()) {
            std::error_code retry_ec;
            fs::remove(stdout_path, retry_ec);
            retry_ec.clear();
            fs::remove(stderr_path, retry_ec);
            if (task.retry_delay_ms > 0 &&
                !build_cancel::interruptible_sleep_ms(task.retry_delay_ms))
                break;
            ++attempts;
            result = nift_run_process(spec, false, false);
        }
        out.report.attempts = attempts;
    }
    clear_input_caches();
    const long long execute_ms = elapsed_ms(execute_start);
    out.report.execute_ms = execute_ms;
    bool audit_incomplete = audit_mechanism_unavailable;
    bool observed_contract_changed = false;
    bool observed_unsafe = false;
    bool strict_violation = false;
    if (audit_active) {
        std::ifstream audit_in(audit_log);
        std::set<std::string> undeclared_inputs, undeclared_outputs;
        std::set<std::string> all_inputs, all_outputs;
        std::regex syscall_re(R"(^([0-9]+)\s+([A-Za-z0-9_]+)\()");
        std::regex quoted_re(R"(\"([^\"]*)\")");
        std::regex return_pid_re(R"(=\s+([0-9]+)\s*$)");
        std::regex success_re(R"(=\s+0\s*$)");
        std::string line;
        const fs::path task_cwd = spec.cwd.empty() ? root_ : spec.cwd;
        std::map<long long, fs::path> pid_cwds;
        while (std::getline(audit_in, line)) {
            std::smatch syscall_match;
            if (!std::regex_search(line, syscall_match, syscall_re)) continue;
            long long pid = 0;
            try { pid = std::stoll(syscall_match[1].str()); } catch (...) { pid = 0; }
            const std::string syscall = syscall_match[2].str();
            if (!pid_cwds.count(pid)) pid_cwds[pid] = task_cwd;
            if (syscall == "clone" || syscall == "fork" || syscall == "vfork" ||
                syscall == "clone3") {
                std::smatch child_match;
                if (std::regex_search(line, child_match, return_pid_re)) {
                    try {
                        const long long child = std::stoll(child_match[1].str());
                        if (child > 0 && !pid_cwds.count(child)) pid_cwds[child] = pid_cwds[pid];
                    } catch (...) {}
                }
                continue;
            }
            const bool is_open = syscall == "open" || syscall == "openat" ||
                                 syscall == "openat2" || syscall == "creat";
            bool writes = syscall == "creat" || syscall == "rename" || syscall == "renameat" ||
                          syscall == "renameat2" || syscall == "unlink" ||
                          syscall == "unlinkat" || syscall == "rmdir" || syscall == "mkdir" ||
                          syscall == "mkdirat" || syscall == "symlink" ||
                          syscall == "symlinkat" || syscall == "link" || syscall == "linkat" ||
                          syscall == "truncate" || syscall == "chmod" || syscall == "chown";
            if (is_open) {
                const bool write_flags = line.find("O_WRONLY") != std::string::npos ||
                                         line.find("O_RDWR") != std::string::npos ||
                                         line.find("O_CREAT") != std::string::npos ||
                                         line.find("O_TRUNC") != std::string::npos;
                writes = write_flags || syscall == "creat";
            }
            const bool is_chdir = syscall == "chdir" || syscall == "fchdir";
            const bool reads = !writes && !is_chdir &&
                (is_open || syscall == "stat" || syscall == "lstat" ||
                 syscall == "newfstatat" || syscall == "statx" || syscall == "access" ||
                 syscall == "faccessat" || syscall == "faccessat2" ||
                 syscall == "readlink" || syscall == "readlinkat");
            if (!writes && !reads && !is_chdir) continue;
            if (line.find("= -1 ENOENT") != std::string::npos) continue;
            const fs::path current_cwd = pid_cwds.count(pid) ? pid_cwds[pid] : task_cwd;
            for (std::sregex_iterator it(line.begin(), line.end(), quoted_re), end;
                 it != end; ++it) {
                const std::string raw_path = (*it)[1].str();
                if (raw_path.empty() || raw_path.find('\0') != std::string::npos) continue;
                fs::path path(raw_path);
                if (path.is_relative()) path = current_cwd / path;
                path = path.lexically_normal();
                if (is_chdir) {
                    if (std::regex_search(line, success_re)) pid_cwds[pid] = path;
                    continue;
                }
                if (!filesystem::path_within(root_, path) && path != root_) {
                    const std::string absolute = path.generic_string();
                    const bool system_path =
                        absolute == "/" ||
                        absolute.rfind("/usr/", 0) == 0 || absolute == "/usr" ||
                        absolute.rfind("/lib/", 0) == 0 || absolute == "/lib" ||
                        absolute.rfind("/lib64/", 0) == 0 || absolute == "/lib64" ||
                        absolute.rfind("/bin/", 0) == 0 || absolute == "/bin" ||
                        absolute.rfind("/sbin/", 0) == 0 || absolute == "/sbin" ||
                        absolute.rfind("/etc/", 0) == 0 || absolute == "/etc" ||
                        absolute.rfind("/proc/", 0) == 0 || absolute == "/proc" ||
                        absolute.rfind("/dev/", 0) == 0 || absolute == "/dev" ||
                        absolute.rfind("/sys/", 0) == 0 || absolute == "/sys";
                    std::error_code dir_ec;
                    if (!system_path && !fs::is_directory(path, dir_ec)) {
                        audit_incomplete = true;
                        undeclared_inputs.insert(absolute);
                    }
                    continue;
                }
                const std::string relative = path.lexically_relative(root_).generic_string();
                if (relative.empty() || is_private_task_path(relative)) continue;
                if (filesystem::path_within(path, cache_.root())) continue;
                if (writes) {
                    all_outputs.insert(relative);
                    if (!output_path_allowed(task.outputs, relative))
                        undeclared_outputs.insert(relative);
                } else if (reads) {
                    if (task.is_script() && relative == task.script) continue;
                    all_inputs.insert(relative);
                    if (input_paths_for_task(task.inputs, relative)) continue;
                    if (output_path_allowed(task.outputs, relative)) continue;
                    undeclared_inputs.insert(relative);
                }
            }
        }
        audit_in.close();
        std::error_code size_ec;
        const auto audit_size = fs::file_size(audit_log, size_ec);
        if (size_ec || audit_size == 0) {
            audit_incomplete = true;
        } else {
            std::ifstream tail_in(audit_log, std::ios::binary);
            if (tail_in) {
                tail_in.seekg(static_cast<std::streamoff>(audit_size - 1));
                char last = '\n';
                tail_in.get(last);
                if (last != '\n') audit_incomplete = true;
            }
        }
        std::error_code audit_ec;
        fs::remove(audit_log, audit_ec);
        out.report.undeclared_inputs.assign(undeclared_inputs.begin(), undeclared_inputs.end());
        out.report.undeclared_outputs.assign(undeclared_outputs.begin(), undeclared_outputs.end());
        out.report.observed_inputs.assign(all_inputs.begin(), all_inputs.end());
        out.report.observed_outputs.assign(all_outputs.begin(), all_outputs.end());
        if (!out.report.undeclared_inputs.empty())
            diagnostic("task '" + node.name + "' observed undeclared inputs: " +
                       [&]() {
                           std::string joined;
                           for (const auto& item : out.report.undeclared_inputs) {
                               if (!joined.empty()) joined += ", ";
                               joined += item;
                           }
                           return joined;
                       }());
        if (!out.report.undeclared_outputs.empty())
            diagnostic("task '" + node.name + "' observed undeclared outputs: " +
                       [&]() {
                           std::string joined;
                           for (const auto& item : out.report.undeclared_outputs) {
                               if (!joined.empty()) joined += ", ";
                               joined += item;
                           }
                           return joined;
                       }());
        if (options_.infer_inputs && !out.report.undeclared_inputs.empty()) {
            out.report.suggested_inputs = out.report.undeclared_inputs;
            diagnostic("task '" + node.name +
                       "' suggested inputs (not applied to cache key): " +
                       [&]() {
                           std::string joined;
                           for (const auto& item : out.report.suggested_inputs) {
                               if (!joined.empty()) joined += ", ";
                               joined += item;
                           }
                           return joined;
                       }());
        }
        if (audit_incomplete)
            diagnostic("filesystem audit trace for '" + node.name + "' was incomplete");
        if (strict_dependency_mode &&
            (audit_incomplete || !undeclared_inputs.empty() || !undeclared_outputs.empty())) {
            strict_violation = true;
        }
        if (observed_dependency_mode) {
            observed_unsafe = !undeclared_outputs.empty();
            observed_contract_changed =
                out.report.observed_inputs != previous_state.observed_inputs;
        }
    }
    bool stdout_truncated = false, stderr_truncated = false;
    out.report.stdout_log = redact_secrets_copy(
        read_log_capture(stdout_path, kLogCaptureLimit, stdout_truncated), secret_values);
    out.report.stderr_log = redact_secrets_copy(
        read_log_capture(stderr_path, kLogCaptureLimit, stderr_truncated), secret_values);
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
    if (strict_violation) {
        std::string detail;
        if (audit_incomplete) detail = "incomplete audit trace";
        if (!out.report.undeclared_inputs.empty()) {
            if (!detail.empty()) detail += "; ";
            detail += "undeclared inputs: ";
            for (std::size_t i = 0; i < out.report.undeclared_inputs.size(); ++i) {
                if (i) detail += ", ";
                detail += out.report.undeclared_inputs[i];
            }
        }
        if (!out.report.undeclared_outputs.empty()) {
            if (!detail.empty()) detail += "; ";
            detail += "undeclared outputs: ";
            for (std::size_t i = 0; i < out.report.undeclared_outputs.size(); ++i) {
                if (i) detail += ", ";
                detail += out.report.undeclared_outputs[i];
            }
        }
        return mark_failed("strict dependency contract violation for '" + node.name +
                           "': " + detail, 1, "failed");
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
        if (recheck_fp.key != fp.key) {
            std::vector<std::string> changed;
            for (const auto& item : fingerprint_inputs(recheck_fp)) {
                const auto old = fingerprint_inputs(fp).find(item.first);
                if (old == fingerprint_inputs(fp).end())
                    changed.push_back("input-added " + item.first);
                else if (old->second.type != item.second.type ||
                         old->second.size != item.second.size ||
                         old->second.sha256 != item.second.sha256 ||
                         old->second.link_target != item.second.link_target ||
                         old->second.mode != item.second.mode)
                    changed.push_back("input-changed " + item.first);
            }
            for (const auto& item : fingerprint_inputs(fp))
                if (!fingerprint_inputs(recheck_fp).count(item.first))
                    changed.push_back("input-removed " + item.first);
            for (const auto& item : recheck_fp.env_hashes) {
                const auto old = fp.env_hashes.find(item.first);
                if (old == fp.env_hashes.end() || old->second != item.second)
                    changed.push_back("environment-changed " + item.first);
            }
            for (const auto& item : recheck_fp.env_input_hashes) {
                const auto old = fp.env_input_hashes.find(item.first);
                if (old == fp.env_input_hashes.end() || old->second != item.second)
                    changed.push_back("env-input-changed " + item.first);
            }
            for (const auto& item : recheck_fp.toolchain_hashes) {
                const auto old = fp.toolchain_hashes.find(item.first);
                if (old == fp.toolchain_hashes.end() || old->second != item.second)
                    changed.push_back("toolchain-changed " + item.first);
            }
            for (const auto& item : recheck_fp.external_hashes) {
                const auto old = fp.external_hashes.find(item.first);
                if (old == fp.external_hashes.end() || old->second != item.second)
                    changed.push_back("external-input-changed " + item.first);
            }
            for (const auto& item : recheck_fp.lockfile_hashes) {
                const auto old = fp.lockfile_hashes.find(item.first);
                if (old == fp.lockfile_hashes.end() || old->second != item.second)
                    changed.push_back("lockfile-changed " + item.first);
            }
            std::string detail;
            for (const auto& item : changed) {
                if (!detail.empty()) detail += ", ";
                detail += item;
                const std::size_t space = item.find(' ');
                out.report.reasons.push_back(Reason{
                    space == std::string::npos ? item : item.substr(0, space),
                    space == std::string::npos ? std::string() : item.substr(space + 1),
                    {}, {}});
            }
            if (detail.empty()) detail = "task fingerprint changed during execution";
            return mark_failed("task inputs changed during execution: " + detail +
                               "; result not cached", 1, "failed");
        }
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

    if (observed_dependency_mode && !audit_incomplete && !observed_unsafe) {
        save_observed_contract(root_, node.name, out.report.observed_inputs,
                               out.report.observed_outputs);
    }
    if (observed_dependency_mode &&
        (observed_contract_changed || audit_incomplete || observed_unsafe)) {
        if (!audit_incomplete) {
            if (!save_observed_contract(root_, node.name, out.report.observed_inputs,
                                        out.report.observed_outputs))
                diagnostic("cannot persist observed dependency contract for '" + node.name + "'");
        }
        if (observed_unsafe)
            diagnostic("observed task '" + node.name +
                       "' wrote undeclared outputs; result not cached");
        remove_task_state(root_, node.name);
        out.report.status = "executed";
        out.report.action = "execute";
        out.report.source = distributed_executed ? "distributed-worker" : "execution";
        out.report.exit_code = 0;
        out.report.duration_ms = elapsed();
        out.report.success = true;
        out.success = true;
        out.result_fingerprint = result_fingerprint_from_outputs(fp.key, outputs) + ":observed";
        out.content_fingerprint = content_fingerprint_from_outputs(outputs) + ":observed";
        return out;
    }
    bool manifest_published = false;
    const bool audit_uncacheable = task.dependency_mode == "audit" && audit_incomplete;
    if (audit_uncacheable) {
        out.report.cacheable = false;
        out.report.reasons.push_back(Reason{"audit-incomplete", {}, {}, {}});
        diagnostic("dependencyMode 'audit' trace for '" + node.name +
                   "' was incomplete; result not cached");
    }
    const bool want_local_publish = task.cache && use_cache && key_held &&
                                    publish_lock_held && runtime_.local_write && !is_cancelled() &&
                                    !audit_uncacheable;
    const bool want_remote_publish = task.cache && cache_enabled_ && key_held && remote_ &&
                                     remote_->write_enabled() && !remote_manifest_rejected &&
                                     !is_cancelled() && !audit_uncacheable;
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
        if (config_.task_cache_retain_logs && secret_values.empty()) {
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
            std::vector<std::pair<std::string, fs::path>> upload_objects;
            std::set<std::string> attempted;
            for (const auto& entry : manifest.outputs) {
                if (entry.type != "file") continue;
                if (!attempted.insert(entry.sha256).second) continue;
                upload_objects.emplace_back(entry.sha256, root_ / entry.path);
            }
            if (!upload_objects.empty()) {
                std::uint64_t uploaded_bytes = 0;
                if (!remote_->put_objects_batch(upload_objects, 4, upload_error,
                                                &uploaded_bytes)) {
                    upload_ok = false;
                } else {
                    out.report.bytes_uploaded += static_cast<long long>(uploaded_bytes);
                }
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
            if (runtime_.remote.configured && runtime_.remote.sign_required && remote_) {
                if (!remote_->sign_manifest(manifest, publish_error)) {
                    diagnostic("cannot sign local cache manifest for '" + node.name + "': " +
                               publish_error);
                    if (publish_lock_held) { publish_lock.unlock(); publish_lock_held = false; }
                    return mark_failed("remote cache signing required but failed: " +
                                       publish_error, 1, "failed");
                }
            }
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
        if (audit_uncacheable) {
            remove_task_state(root_, node.name);
        } else {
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
        state.lockfile_hashes = fp.lockfile_hashes;
        state.dependencies = fp.dependencies;
        state.content_dependencies = fp.content_dependencies;
        state.inputs = fp.input_snapshot ? fp.input_snapshot->entries
                                         : std::map<std::string, InputEntry>{};
        if (observed_dependency_mode) {
            state.observed_inputs = out.report.observed_inputs;
            state.observed_outputs = out.report.observed_outputs;
        } else {
            state.observed_inputs = previous_state.observed_inputs;
            state.observed_outputs = previous_state.observed_outputs;
        }
        state.outputs = outputs;
        refresh_output_signatures(root_, state.outputs);
        state.last_success_unix = std::to_string(unix_seconds());
        state.last_duration_ms = execute_ms;
        std::string state_write_error;
        if (!write_task_state(root_, state, state_write_error)) diagnostic(state_write_error);
        }
    }
    if (is_cancelled()) {
        if (manifest_published) invalidate_entry();
        return mark_failed("task cancelled", build_cancel::exit_code(), "cancelled");
    }

    out.report.status = "executed";
    out.report.action = "execute";
    out.report.source = distributed_executed ? "distributed-worker" : "execution";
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
    if (report.persistent) d["persistent"] = true;
    if (report.attempts > 1) d["attempts"] = report.attempts;
    if (!report.distributed_worker.empty()) d["distributed_worker"] = report.distributed_worker;
    if (report.service_pid > 0) d["service_pid"] = static_cast<double>(report.service_pid);
    if (!report.service_log.empty()) d["service_log"] = report.service_log;
    if (report.readiness_ms > 0) d["readiness_ms"] = static_cast<double>(report.readiness_ms);
    if (!report.undeclared_inputs.empty()) {
        json::Document array = json::Document::make_array();
        for (const auto& item : report.undeclared_inputs) array.push_back(item);
        d["undeclared_inputs"] = array;
    }
    if (!report.undeclared_outputs.empty()) {
        json::Document array = json::Document::make_array();
        for (const auto& item : report.undeclared_outputs) array.push_back(item);
        d["undeclared_outputs"] = array;
    }
    if (!report.suggested_inputs.empty()) {
        json::Document array = json::Document::make_array();
        for (const auto& item : report.suggested_inputs) array.push_back(item);
        d["suggested_inputs"] = array;
    }
    if (!report.observed_inputs.empty()) {
        json::Document array = json::Document::make_array();
        for (const auto& item : report.observed_inputs) array.push_back(item);
        d["observed_inputs"] = array;
    }
    if (!report.observed_outputs.empty()) {
        json::Document array = json::Document::make_array();
        for (const auto& item : report.observed_outputs) array.push_back(item);
        d["observed_outputs"] = array;
    }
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
            if (arg == "--distributed") { options.distributed = true; continue; }
            if (arg == "--distributed-source") { options.distributed_source = true; continue; }
            if (arg == "--shard" || arg.rfind("--shard=", 0) == 0) {
                std::string text;
                if (arg == "--shard") {
                    if (i + 1 >= argc) { error = "--shard requires INDEX/TOTAL"; return false; }
                    text = argv[++i];
                } else text = arg.substr(8);
                const std::size_t slash = text.find('/');
                if (slash == std::string::npos ||
                    !parse_positive_int(text.substr(0, slash), 1, 1000, options.shard_index) ||
                    !parse_positive_int(text.substr(slash + 1), 1, 1000, options.shard_total) ||
                    options.shard_index > options.shard_total) {
                    error = "--shard must be INDEX/TOTAL with 1 <= INDEX <= TOTAL <= 1000";
                    return false;
                }
                continue;
            }
            if (arg == "--coordinator" || arg.rfind("--coordinator=", 0) == 0) {
                if (arg == "--coordinator") {
                    if (i + 1 >= argc || std::string(argv[i + 1]).empty()) {
                        error = "--coordinator requires a URL"; return false;
                    }
                    options.coordinator_url = argv[++i];
                } else {
                    options.coordinator_url = arg.substr(14);
                    if (options.coordinator_url.empty()) {
                        error = "--coordinator requires a URL"; return false;
                    }
                }
                continue;
            }
            if (arg == "--coordinator-project" || arg.rfind("--coordinator-project=", 0) == 0) {
                if (arg == "--coordinator-project") {
                    if (i + 1 >= argc || std::string(argv[i + 1]).empty()) {
                        error = "--coordinator-project requires a name"; return false;
                    }
                    options.coordinator_project = argv[++i];
                } else {
                    options.coordinator_project = arg.substr(22);
                    if (options.coordinator_project.empty()) {
                        error = "--coordinator-project requires a name"; return false;
                    }
                }
                continue;
            }
            if (arg == "--coordinator-token-env" || arg.rfind("--coordinator-token-env=", 0) == 0) {
                if (arg == "--coordinator-token-env") {
                    if (i + 1 >= argc || std::string(argv[i + 1]).empty()) {
                        error = "--coordinator-token-env requires a variable name"; return false;
                    }
                    options.coordinator_token_env = argv[++i];
                } else {
                    options.coordinator_token_env = arg.substr(24);
                    if (options.coordinator_token_env.empty()) {
                        error = "--coordinator-token-env requires a variable name"; return false;
                    }
                }
                continue;
            }
            if (arg == "--distributed-timeout-seconds" || arg.rfind("--distributed-timeout-seconds=", 0) == 0) {
                std::string text;
                if (arg.find('=') != std::string::npos) text = arg.substr(arg.find('=') + 1);
                else {
                    if (i + 1 >= argc) { error = arg + " requires an integer"; return false; }
                    text = argv[++i];
                }
                if (!parse_positive_int(text, 1, 86400, options.distributed_timeout_seconds)) {
                    error = "--distributed-timeout-seconds must be an integer between 1 and 86400";
                    return false;
                }
                continue;
            }
            if (arg == "--distributed-poll-ms" || arg.rfind("--distributed-poll-ms=", 0) == 0) {
                std::string text;
                if (arg.find('=') != std::string::npos) text = arg.substr(arg.find('=') + 1);
                else {
                    if (i + 1 >= argc) { error = arg + " requires an integer"; return false; }
                    text = argv[++i];
                }
                if (!parse_positive_int(text, 10, 60000, options.distributed_poll_ms)) {
                    error = "--distributed-poll-ms must be an integer between 10 and 60000";
                    return false;
                }
                continue;
            }
            if (arg == "--audit-inputs") { options.audit_inputs = true; continue; }
            if (arg == "--audit-outputs") { options.audit_outputs = true; continue; }
            if (arg == "--infer-inputs") { options.infer_inputs = true; continue; }
            if (arg.rfind("--watch-interval-ms=", 0) == 0) {
                if (!parse_nonnegative_long(arg.substr(20), options.watch_interval_ms) ||
                    options.watch_interval_ms <= 0) {
                    error = "--watch-interval-ms must be a positive integer";
                    return false;
                }
                continue;
            }
            if (arg == "--watch-interval-ms" || arg == "--interval-ms") {
                if (i + 1 >= argc || !parse_nonnegative_long(argv[i + 1], options.watch_interval_ms) ||
                    options.watch_interval_ms <= 0) {
                    error = arg + " requires a positive integer";
                    return false;
                }
                ++i;
                continue;
            }
            if (arg.rfind("--watch-debounce-ms=", 0) == 0) {
                if (!parse_nonnegative_long(arg.substr(21), options.watch_debounce_ms)) {
                    error = "--watch-debounce-ms must be a non-negative integer";
                    return false;
                }
                continue;
            }
            if (arg == "--watch-debounce-ms" || arg == "--debounce-ms") {
                if (i + 1 >= argc || !parse_nonnegative_long(argv[i + 1], options.watch_debounce_ms)) {
                    error = arg + " requires a non-negative integer";
                    return false;
                }
                ++i;
                continue;
            }
            if (arg.rfind("--watch-max-runs=", 0) == 0) {
                if (!parse_nonnegative_long(arg.substr(18), options.watch_max_runs)) {
                    error = "--watch-max-runs must be a non-negative integer";
                    return false;
                }
                continue;
            }
            if (arg == "--watch-max-runs") {
                if (i + 1 >= argc || !parse_nonnegative_long(argv[i + 1], options.watch_max_runs)) {
                    error = "--watch-max-runs requires a non-negative integer";
                    return false;
                }
                ++i;
                continue;
            }
            if (arg == "--affected") { options.affected = true; continue; }
            if (arg == "--all-projects") { options.all_projects = true; continue; }
            if (arg == "--staged") { options.affected_staged = true; continue; }
            if (arg == "--unstaged") { options.affected_unstaged = true; continue; }
            if (arg.rfind("--html=", 0) == 0) {
                options.graph_html_path = arg.substr(7);
                if (options.graph_html_path.empty()) { error = "--html requires a path"; return false; }
                continue;
            }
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
    all_roots.reserve(config.tasks.size());
    for (const auto& entry : config.tasks) all_roots.push_back(entry.first);
    if (all_roots.empty()) return affected;
    GraphResult all_graph = build_graph(config, all_roots, {});

    std::unordered_set<std::string> global_paths;
    global_paths.reserve(16 + config.workspace_projects.size() * 2);
    for (const char* name : {".nift/config.json", "package.json", "pnpm-workspace.yaml",
                             "package-lock.json", "pnpm-lock.yaml", "yarn.lock",
                             "bun.lock", "bun.lockb"})
        global_paths.insert(name);
    for (const auto& project : config.workspace_projects) {
        if (!project.metadata_file.empty()) global_paths.insert(project.metadata_file);
        global_paths.insert(project.path + "/package.json");
    }

    auto pattern_prefix = [](const std::string& raw) {
        std::string body = pattern_is_exclusion(raw) ? pattern_body(raw) : raw;
        std::string prefix;
        std::size_t begin = 0;
        while (begin <= body.size()) {
            const std::size_t slash = body.find('/', begin);
            const std::size_t stop = slash == std::string::npos ? body.size() : slash;
            const std::string segment = body.substr(begin, stop - begin);
            if (segment.find('*') != std::string::npos || segment.find('?') != std::string::npos)
                break;
            if (!prefix.empty()) prefix.push_back('/');
            prefix += segment;
            if (slash == std::string::npos) break;
            begin = slash + 1;
        }
        return prefix;
    };

    struct InputGroup {
        const TaskDefinition* rep = nullptr;
        std::vector<std::string> tasks;
    };
    struct OutputGroup {
        const TaskDefinition* rep = nullptr;
        std::vector<std::string> tasks;
    };
    std::vector<InputGroup> input_groups;
    std::vector<OutputGroup> output_groups;
    std::unordered_map<std::string, std::size_t> input_group_keys;
    std::unordered_map<std::string, std::size_t> output_group_keys;
    std::unordered_map<std::string, std::vector<std::size_t>> input_prefix_index;
    std::unordered_map<std::string, std::vector<std::size_t>> exclusion_prefix_index;
    std::unordered_map<std::string, std::vector<std::size_t>> output_prefix_index;
    std::vector<std::size_t> input_global_groups;
    std::vector<std::size_t> exclusion_global_groups;
    std::vector<std::size_t> output_global_groups;
    for (const auto& entry : config.tasks) {
        const auto& task = entry.second;
        std::string key;
        for (const auto& item : task.inputs) { key += item; key.push_back('\x1f'); }
        key.push_back('\x1e');
        for (const auto& item : task.lockfile_inputs) { key += item; key.push_back('\x1f'); }
        key.push_back('\x1e');
        key += task.project_path;
        key.push_back('\x1e');
        key += task.inputs.empty() ? "1" : "0";
        auto found_group = input_group_keys.find(key);
        std::size_t input_group = 0;
        if (found_group == input_group_keys.end()) {
            input_group = input_groups.size();
            input_group_keys.emplace(std::move(key), input_group);
            input_groups.push_back(InputGroup{&task, {}});
            if (task.inputs.empty()) {
                if (task.project_path.empty()) input_global_groups.push_back(input_group);
                else {
                    const auto& bucket = input_prefix_index[task.project_path];
                    (void)bucket;
                    input_prefix_index[task.project_path].push_back(input_group);
                }
            } else {
                bool has_positive = false;
                for (const auto& pattern : task.inputs) {
                    if (pattern_is_exclusion(pattern)) {
                        const std::string prefix = pattern_prefix(pattern);
                        if (prefix.empty()) exclusion_global_groups.push_back(input_group);
                        else exclusion_prefix_index[prefix].push_back(input_group);
                        continue;
                    }
                    has_positive = true;
                    const std::string prefix = pattern_prefix(pattern);
                    if (prefix.empty()) input_global_groups.push_back(input_group);
                    else input_prefix_index[prefix].push_back(input_group);
                }
                // A task with only exclusions matches no positive files; keep it
                // out of the matching index while still indexing exclusions.
                (void)has_positive;
            }
            for (const auto& lock : task.lockfile_inputs)
                input_prefix_index[lock].push_back(input_group);
        } else {
            input_group = found_group->second;
        }
        input_groups[input_group].tasks.push_back(entry.first);

        std::string out_key;
        for (const auto& item : task.outputs) { out_key += item; out_key.push_back('\x1f'); }
        auto found_out = output_group_keys.find(out_key);
        std::size_t out_group = 0;
        if (found_out == output_group_keys.end()) {
            out_group = output_groups.size();
            output_group_keys.emplace(std::move(out_key), out_group);
            output_groups.push_back(OutputGroup{&task, {}});
            bool has_positive = false;
            for (const auto& pattern : task.outputs) {
                if (pattern_is_exclusion(pattern)) continue;
                has_positive = true;
                const std::string prefix = pattern_prefix(pattern);
                if (prefix.empty()) output_global_groups.push_back(out_group);
                else output_prefix_index[prefix].push_back(out_group);
            }
            (void)has_positive;
        } else {
            out_group = found_out->second;
        }
        output_groups[out_group].tasks.push_back(entry.first);
    }

    std::unordered_map<std::string, std::vector<std::string>> tasks_by_project;
    for (const auto& entry : config.tasks)
        if (!entry.second.project_id.empty())
            tasks_by_project[entry.second.project_id].push_back(entry.first);
    struct ProjectPathEntry { std::size_t order; std::string id; };
    std::unordered_map<std::string, std::vector<ProjectPathEntry>> projects_by_path;
    for (std::size_t i = 0; i < config.workspace_projects.size(); ++i) {
        const auto& project = config.workspace_projects[i];
        projects_by_path[project.path].push_back(ProjectPathEntry{i, project.id});
    }

    auto add_prefix_candidates = [](const std::string& changed,
                                    const std::unordered_map<std::string, std::vector<std::size_t>>& index,
                                    const std::vector<std::size_t>& globals,
                                    std::vector<std::size_t>& candidates) {
        candidates = globals;
        std::size_t end = changed.size();
        for (;;) {
            const auto found = index.find(changed.substr(0, end));
            if (found != index.end())
                candidates.insert(candidates.end(), found->second.begin(), found->second.end());
            if (end == 0) break;
            const std::size_t slash = changed.rfind('/', end - 1);
            if (slash == std::string::npos) {
                end = 0;
            } else {
                end = slash;
            }
        }
    };

    std::vector<int> input_group_mark(input_groups.size(), 0);
    std::vector<int> exclusion_group_mark(input_groups.size(), 0);
    std::vector<int> output_group_mark(output_groups.size(), 0);
    int generation = 0;
    std::vector<std::size_t> candidates;
    std::vector<std::size_t> exclusion_candidates;
    std::vector<std::size_t> output_candidates;
    bool global_all = false;
    for (const auto& changed : changed_files) {
        if (global_paths.find(changed) != global_paths.end()) {
            global_all = true;
            break;
        }
        if (is_private_task_path(changed)) continue;
        ++generation;
        add_prefix_candidates(changed, input_prefix_index, input_global_groups, candidates);
        bool matched_any = false;
        bool explicitly_excluded = false;
        bool declared_output = false;
        for (const auto id : candidates) {
            if (input_group_mark[id] == generation) continue;
            input_group_mark[id] = generation;
            const auto& group = input_groups[id];
            if (task_matches_changed_file(*group.rep, changed)) {
                for (const auto& name : group.tasks) affected.insert(name);
                matched_any = true;
            }
        }
        add_prefix_candidates(changed, exclusion_prefix_index, exclusion_global_groups,
                              exclusion_candidates);
        for (const auto id : exclusion_candidates) {
            if (exclusion_group_mark[id] == generation) continue;
            exclusion_group_mark[id] = generation;
            if (path_is_excluded(input_groups[id].rep->inputs, changed)) {
                explicitly_excluded = true;
                break;
            }
        }
        if (matched_any) continue;
        if (explicitly_excluded) continue;
        add_prefix_candidates(changed, output_prefix_index, output_global_groups,
                              output_candidates);
        for (const auto id : output_candidates) {
            if (output_group_mark[id] == generation) continue;
            output_group_mark[id] = generation;
            if (output_path_allowed(output_groups[id].rep->outputs, changed)) {
                declared_output = true;
                break;
            }
        }
        if (declared_output) continue;
        bool owned_by_project = false;
        if (config.workspace.enabled) {
            const ProjectPathEntry* owner = nullptr;
            std::size_t end = changed.size();
            for (;;) {
                const auto found = projects_by_path.find(changed.substr(0, end));
                if (found != projects_by_path.end()) {
                    for (const auto& entry : found->second)
                        if (owner == nullptr || entry.order < owner->order) owner = &entry;
                }
                if (end == 0) break;
                const std::size_t slash = changed.rfind('/', end - 1);
                end = slash == std::string::npos ? 0 : slash;
            }
            if (owner != nullptr) {
                owned_by_project = true;
                const auto found = tasks_by_project.find(owner->id);
                if (found != tasks_by_project.end())
                    for (const auto& name : found->second) affected.insert(name);
            }
        }
        if (!owned_by_project) {
            global_all = true;
            break;
        }
        if (affected.size() == config.tasks.size()) break;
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
        std::string out;
        out.reserve(config.tasks.size() * 420 + 64);
        auto append_string = [&](const std::string& value) {
            out.push_back('"');
            json::Document::append_escaped_string(out, value);
            out.push_back('"');
        };
        auto append_array = [&](const std::vector<std::string>& values, bool unique = false) {
            out.push_back('[');
            std::set<std::string> seen;
            bool first = true;
            for (const auto& value : values) {
                if (unique && !seen.insert(value).second) continue;
                if (!first) out.push_back(',');
                first = false;
                append_string(value);
            }
            out.push_back(']');
        };
        auto append_key = [&](const char* key) {
            out.push_back(',');
            append_string(key);
            out.push_back(':');
        };
        out += "{\n  \"tasks\": [";
        bool first_task = true;
        for (const auto& entry : config.tasks) {
            const auto& task = entry.second;
            if (!first_task) out.push_back(',');
            first_task = false;
            out += "\n    {\"name\":";
            append_string(entry.first);
            if (graph) {
                append_key("dependsOn");
                append_array(task.depends_on, true);
            } else {
                if (!task.description.empty()) { append_key("description"); append_string(task.description); }
                if (task.has_command()) { append_key("command"); append_string(task.command); }
                if (task.is_script()) { append_key("script"); append_string(task.script); }
                append_key("cache"); out += task.cache ? "true" : "false";
                append_key("portable"); out += task.portable ? "true" : "false";
                append_key("persistent"); out += task.persistent ? "true" : "false";
                if (!task.readiness_command.empty()) {
                    append_key("readiness");
                    out += "{\"command\":"; append_string(task.readiness_command);
                    out += ",\"timeoutSeconds\":" + std::to_string(task.readiness_timeout_seconds);
                    out += ",\"intervalMs\":" + std::to_string(task.readiness_interval_ms) + "}";
                }
                if (!task.services.empty()) { append_key("services"); append_array(task.services); }
                if (!task.env_mode.empty()) { append_key("envMode"); append_string(task.env_mode); }
                if (!task.env_allow.empty()) { append_key("envAllow"); append_array(task.env_allow); }
                if (!task.env_pass_through.empty()) { append_key("envPassThrough"); append_array(task.env_pass_through); }
                if (!task.env_secret.empty()) { append_key("secretEnv"); append_array(task.env_secret); }
                if (task.expand_enabled) {
                    append_key("expand");
                    out += "{\"items\":"; append_array(task.expand_items);
                    out += ",\"fromFiles\":"; append_array(task.expand_from_files);
                    out.push_back('}');
                }
                append_key("provenance");
                std::vector<std::string> provenance = {".nift/config.json"};
                if (!task.project_id.empty()) {
                    for (const auto& project : config.workspace_projects) {
                        if (project.id == task.project_id && !project.metadata_file.empty()) {
                            provenance.push_back(project.metadata_file);
                            break;
                        }
                    }
                }
                append_array(provenance);
                append_key("dependsOn"); append_array(task.depends_on);
                append_key("inputs"); append_array(task.inputs);
                append_key("outputs"); append_array(task.outputs);
                if (!task.lockfile_inputs.empty()) { append_key("lockfileInputs"); append_array(task.lockfile_inputs); }
                if (task.dependency_mode != "declared") { append_key("dependencyMode"); append_string(task.dependency_mode); }
                append_key("distributed"); out += task.distributed_allowed ? "true" : "false";
                if (!task.cwd.empty()) { append_key("cwd"); append_string(task.cwd); }
                append_key("env");
                out.push_back('[');
                bool first_env = true;
                for (const auto& env_item : task.env) {
                    if (!first_env) out.push_back(',');
                    first_env = false;
                    append_string(env_item.first);
                }
                out.push_back(']');
                append_key("args"); append_array(task.args);
                append_key("resources");
                out += "{\"cpu\":" + std::to_string(task.resources.cpu) +
                       ",\"memoryMb\":" + std::to_string(task.resources.memory_mb);
                for (const auto& resource : task.resources.named) {
                    out.push_back(',');
                    append_string(resource.first);
                    out.push_back(':');
                    out += std::to_string(resource.second);
                }
                out.push_back('}');
                if (!task.exclusive_resources.empty()) { append_key("exclusiveResources"); append_array(task.exclusive_resources); }
                if (!task.project_id.empty()) { append_key("project"); append_string(task.project_id); }
                if (!task.toolchain_refs.empty()) { append_key("toolchains"); append_array(task.toolchain_refs); }
                if (!task.external_inputs.empty()) { append_key("externalInputs"); append_array(task.external_inputs); }
            }
            out.push_back('}');
        }
        out += "\n  ]\n}\n";
        std::cout.write(out.data(), static_cast<std::streamsize>(out.size()));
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
    std::vector<std::string> child_stack = stack;
    child_stack.push_back(identity);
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
    set_task_stack_environment(spec.env, child_stack);
    spec.foreground_terminal = true;
#ifndef _WIN32
    spec.use_posix_spawn = true;
#endif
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
    if (runtime.remote.sign_required) {
        if (runtime.remote.signing_key_env.empty() ||
            std::getenv(runtime.remote.signing_key_env.c_str()) == nullptr ||
            *std::getenv(runtime.remote.signing_key_env.c_str()) == '\0') {
            error = "remote cache signatures are required but the signing key environment variable is not configured";
            return runtime;
        }
    }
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

std::string aggregate_placeholder(std::string value, const std::string& token,
                                   const std::string& replacement) {
    std::size_t position = 0;
    while ((position = value.find(token, position)) != std::string::npos) {
        value.replace(position, token.size(), replacement);
        position += replacement.size();
    }
    return value;
}

struct JUnitPartSummary {
    long long tests = 0;
    long long failures = 0;
    long long errors = 0;
    long long skipped = 0;
    std::vector<std::string> testcases;
    std::vector<std::pair<std::string, std::string>> failures_detail;
};

JUnitPartSummary parse_junit_xml(const std::string& xml) {
    JUnitPartSummary summary;
    std::size_t position = 0;
    static const std::regex name_re(R"re(name="([^"]*)")re");
    static const std::regex message_re(R"re(message="([^"]*)")re");
    while (true) {
        const std::size_t start = xml.find("<testcase", position);
        if (start == std::string::npos) break;
        const std::size_t self_end = xml.find("/>", start);
        const std::size_t close_end = xml.find("</testcase>", start);
        std::size_t end = std::string::npos;
        if (self_end != std::string::npos && (close_end == std::string::npos || self_end < close_end))
            end = self_end + 2;
        else if (close_end != std::string::npos)
            end = close_end + 11;
        else break;
        const std::string fragment = xml.substr(start, end - start);
        ++summary.tests;
        const bool has_failure = fragment.find("<failure") != std::string::npos;
        const bool has_error = fragment.find("<error") != std::string::npos;
        const bool has_skipped = fragment.find("<skipped") != std::string::npos;
        if (has_failure) ++summary.failures;
        if (has_error) ++summary.errors;
        if (has_skipped) ++summary.skipped;
        std::string test_name;
        std::smatch match;
        if (std::regex_search(fragment, match, name_re)) test_name = match[1].str();
        if (has_failure || has_error) {
            std::string message;
            if (std::regex_search(fragment, match, message_re)) message = match[1].str();
            if (message.empty()) message = has_failure ? "test failure" : "test error";
            summary.failures_detail.emplace_back(test_name.empty() ? fragment.substr(0, 80) : test_name,
                                                message);
        }
        summary.testcases.push_back(fragment);
        position = end;
    }
    return summary;
}

std::string xml_escape_text(const std::string& value) {
    std::string out;
    for (char c : value) {
        switch (c) {
            case '&': out += "&amp;"; break;
            case '<': out += "&lt;"; break;
            case '>': out += "&gt;"; break;
            case '"': out += "&quot;"; break;
            case '\'': out += "&apos;"; break;
            default: out.push_back(c); break;
        }
    }
    return out;
}

bool aggregate_test_reports(const fs::path& root, const Config& config,
                            const std::vector<TaskReport>& reports,
                            json::Document& summaries, bool& had_error,
                            std::string& error_message) {
    summaries = json::Document::make_array();
    had_error = false;
    error_message.clear();
    std::map<std::string, std::vector<const TaskDefinition*>> groups;
    for (const auto& entry : config.tasks) {
        if (!entry.second.split_parent.empty() && !entry.second.aggregate_only)
            groups[entry.second.split_parent].push_back(&entry.second);
    }
    if (groups.empty()) return true;
    std::map<std::string, const TaskReport*> report_by_task;
    for (const auto& report : reports) report_by_task[report.task] = &report;
    for (auto& [parent, parts] : groups) {
        std::sort(parts.begin(), parts.end(), [](const TaskDefinition* a, const TaskDefinition* b) {
            return a->name < b->name;
        });
        json::Document summary = json::Document::make_object();
        summary["schema_version"] = 1;
        summary["task"] = parent;
        summary["discovered"] = static_cast<double>(parts.size());
        json::Document part_array = json::Document::make_array();
        json::Document failure_array = json::Document::make_array();
        std::vector<std::string> junit_fragments;
        long long total_tests = 0, total_failures = 0, total_errors = 0, total_skipped = 0;
        long long missing_reports = 0;
        std::string aggregate_xml;
        const TaskDefinition* aggregate_def = nullptr;
        auto agg_found = config.tasks.find(parent);
        if (agg_found != config.tasks.end()) aggregate_def = &agg_found->second;
        const std::string cwd_prefix = aggregate_def != nullptr ? aggregate_def->cwd : std::string();
        auto resolve_output = [&](const std::string& template_path) -> fs::path {
            std::string value = template_path;
            value = aggregate_placeholder(value, "{item}", "all");
            value = aggregate_placeholder(value, "{slug}", "all");
            value = aggregate_placeholder(value, "{stem}", "all");
            value = aggregate_placeholder(value, "{index}", "0");
            if (value.empty()) return {};
            fs::path path(value);
            if (!path.is_absolute() && !cwd_prefix.empty()) path = fs::path(cwd_prefix) / path;
            return root / path;
        };
        std::string junit_template;
        std::string json_template;
        if (aggregate_def != nullptr) {
            junit_template = aggregate_def->split_aggregate_junit;
            json_template = aggregate_def->split_aggregate_json;
            if (junit_template.empty()) junit_template = aggregate_def->split_junit_template;
            if (json_template.empty()) json_template = aggregate_def->split_json_template;
        }
        const fs::path aggregate_junit_path = resolve_output(junit_template);
        const fs::path aggregate_json_path = resolve_output(json_template);
        for (const TaskDefinition* part : parts) {
            json::Document item = json::Document::make_object();
            item["task"] = part->name;
            item["item"] = part->split_item;
            const TaskReport* report = nullptr;
            auto found_report = report_by_task.find(part->name);
            if (found_report != report_by_task.end()) report = found_report->second;
            if (report != nullptr) {
                item["status"] = report->status;
                item["exit_code"] = report->exit_code;
                item["duration_ms"] = static_cast<double>(report->duration_ms);
                if (!report->error.empty()) item["error"] = report->error;
                if (report->attempts > 1) item["attempts"] = report->attempts;
            }
            fs::path junit_path;
            if (!part->split_junit_template.empty()) {
                fs::path path(part->split_junit_template);
                if (!path.is_absolute() && !part->cwd.empty()) path = fs::path(part->cwd) / path;
                junit_path = root / path;
            }
            fs::path json_path;
            if (!part->split_json_template.empty()) {
                fs::path path(part->split_json_template);
                if (!path.is_absolute() && !part->cwd.empty()) path = fs::path(part->cwd) / path;
                json_path = root / path;
            }
            JUnitPartSummary parsed;
            bool has_report = false;
            if (!junit_path.empty() && fs::is_regular_file(junit_path)) {
                const auto text = filesystem::read_file_checked(junit_path);
                if (text) {
                    parsed = parse_junit_xml(*text);
                    has_report = true;
                    item["junit"] = junit_path.lexically_relative(root).generic_string();
                }
            }
            if (!json_path.empty() && fs::is_regular_file(json_path)) {
                const auto text = filesystem::read_file_checked(json_path);
                if (text) {
                    json::Document parsed_json;
                    std::string parse_error;
                    if (nift_json::parse(*text, parsed_json, parse_error)) {
                        item["report"] = parsed_json;
                        has_report = true;
                    } else {
                        item["report_error"] = parse_error;
                    }
                    item["report_file"] = json_path.lexically_relative(root).generic_string();
                }
            }
            const bool failed = report == nullptr || !report->success;
            if ((!junit_path.empty() || !json_path.empty()) && !has_report) {
                if (failed) {
                    ++missing_reports;
                } else {
                    ++missing_reports;
                    had_error = true;
                    const std::string message = "missing test report for task '" + part->name + "'";
                    if (error_message.empty()) error_message = message;
                    item["missing_report"] = true;
                }
            }
            if (parsed.tests == 0 && failed) {
                const std::string message = report != nullptr && !report->error.empty()
                    ? report->error : "test task failed without a report";
                const std::string synthetic_name = part->name;
                const std::string fragment =
                    "<testcase classname=\"nift\" name=\"" + xml_escape_text(synthetic_name) +
                    "\"><failure message=\"" + xml_escape_text(message) + "\"/></testcase>";
                junit_fragments.push_back(fragment);
                ++parsed.tests;
                ++parsed.failures;
                parsed.failures_detail.emplace_back(synthetic_name, message);
            }
            for (const auto& item_failure : parsed.failures_detail) {
                json::Document failure = json::Document::make_object();
                failure["task"] = part->name;
                failure["item"] = part->split_item;
                failure["test"] = item_failure.first;
                failure["message"] = item_failure.second;
                failure_array.push_back(failure);
            }
            for (const auto& fragment : parsed.testcases) junit_fragments.push_back(fragment);
            total_tests += parsed.tests;
            total_failures += parsed.failures;
            total_errors += parsed.errors;
            total_skipped += parsed.skipped;
            item["tests"] = static_cast<double>(parsed.tests);
            item["failures"] = static_cast<double>(parsed.failures);
            item["errors"] = static_cast<double>(parsed.errors);
            item["skipped"] = static_cast<double>(parsed.skipped);
            part_array.push_back(item);
        }
        summary["parts"] = part_array;
        json::Document totals = json::Document::make_object();
        totals["parts"] = static_cast<double>(parts.size());
        totals["tests"] = static_cast<double>(total_tests);
        totals["failures"] = static_cast<double>(total_failures);
        totals["errors"] = static_cast<double>(total_errors);
        totals["skipped"] = static_cast<double>(total_skipped);
        totals["missing_reports"] = static_cast<double>(missing_reports);
        summary["totals"] = totals;
        summary["failures"] = failure_array;
        if (!aggregate_junit_path.empty()) {
            aggregate_xml = "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<testsuites>\n";
            aggregate_xml += "  <testsuite name=\"" + xml_escape_text(parent) +
                "\" tests=\"" + std::to_string(total_tests) +
                "\" failures=\"" + std::to_string(total_failures) +
                "\" errors=\"" + std::to_string(total_errors) +
                "\" skipped=\"" + std::to_string(total_skipped) + "\">\n";
            for (const auto& fragment : junit_fragments)
                aggregate_xml += "    " + fragment + "\n";
            aggregate_xml += "  </testsuite>\n</testsuites>\n";
            std::error_code dir_ec;
            fs::create_directories(aggregate_junit_path.parent_path(), dir_ec);
            if (!dir_ec && filesystem::write_file(aggregate_junit_path, aggregate_xml))
                summary["junit"] = aggregate_junit_path.lexically_relative(root).generic_string();
            else {
                had_error = true;
                if (error_message.empty()) error_message = "cannot write aggregated JUnit report " +
                    aggregate_junit_path.generic_string();
            }
        }
        if (!aggregate_json_path.empty()) {
            std::error_code dir_ec;
            fs::create_directories(aggregate_json_path.parent_path(), dir_ec);
            if (!dir_ec && filesystem::write_file(aggregate_json_path, summary.dump(2) + "\n"))
                summary["json"] = aggregate_json_path.lexically_relative(root).generic_string();
            else {
                had_error = true;
                if (error_message.empty()) error_message = "cannot write aggregated test report " +
                    aggregate_json_path.generic_string();
            }
        }
        summaries.push_back(summary);
    }
    return true;
}

int run_tasks_command(int argc, char** argv, const char* self_executable) {
    const Clock::time_point command_start = Clock::now();
    long long config_ms = 0, workspace_ms = 0, graph_ms = 0;
    Config config;
    bool config_loaded = false;
    std::string error;
    const fs::path root = find_task_root(config, config_loaded, error);
    if (root.empty()) {
        console::error("not a Nift project (no .nift/config.json found from " +
                       fs::current_path().generic_string() + ")");
        return 1;
    }
    const Clock::time_point config_start = Clock::now();
    if (!config_loaded && !project_read::load_config(root, config, error)) {
        console::error(error);
        return 1;
    }
    config_ms = elapsed_ms(config_start);
    const Clock::time_point workspace_start = Clock::now();
    if (!expand_workspace_tasks(root, config, error)) {
        console::error(error);
        return 1;
    }
    if (!expand_dynamic_tasks(root, config, error)) {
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
                  << "         --changed-files PATH|-  --profile[=PATH] --trace PATH\n"
                  << "         --shard INDEX/TOTAL  (balanced split-test shard)\n";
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
    std::map<std::string, long long> duration_hints;
    {
        json::Document durations;
        std::string duration_error;
        if (load_json_file(root / ".nift" / "tasks" / "durations.json", durations, duration_error) &&
            durations.is_object()) {
            for (const auto& item : durations.object)
                if (item.second.is_number() && item.second.num > 0)
                    duration_hints[item.first] = static_cast<long long>(item.second.num);
        }
    }
    auto save_duration_hints = [&]() {
        if (options.dry_run || options.list_only || duration_hints.empty()) return;
        json::Document document = json::Document::make_object();
        for (const auto& item : duration_hints)
            document[item.first] = static_cast<double>(item.second);
        std::error_code duration_ec;
        fs::create_directories(root / ".nift" / "tasks", duration_ec);
        if (!duration_ec) {
            std::string ignored;
            (void)save_json_file(root / ".nift" / "tasks" / "durations.json", document);
        }
    };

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
        if (!options.affected && options.project_filters.empty())
            return list_tasks_cli(config, options, options.graph_only);
        Config filtered = std::move(config);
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
    if (options.shard_total > 0) {
        std::vector<std::string> sharded_roots;
        for (const auto& root_name : resolved_roots) {
            auto found_task = config.tasks.find(root_name);
            if (found_task != config.tasks.end() && found_task->second.aggregate_only) {
                std::vector<std::string> parts;
                for (const auto& entry : config.tasks)
                    if (entry.second.split_parent == root_name && !entry.second.aggregate_only &&
                        entry.first != root_name)
                        parts.push_back(entry.first);
                if (parts.empty()) parts = found_task->second.depends_on;
                std::sort(parts.begin(), parts.end(), [&](const std::string& a, const std::string& b) {
                    const long long da = duration_hints.count(a) ? duration_hints[a] : 1;
                    const long long db = duration_hints.count(b) ? duration_hints[b] : 1;
                    if (da != db) return da > db;
                    return a < b;
                });
                std::vector<std::vector<std::string>> buckets(
                    static_cast<std::size_t>(options.shard_total));
                std::vector<long long> loads(static_cast<std::size_t>(options.shard_total), 0);
                for (const auto& part : parts) {
                    std::size_t target = 0;
                    for (std::size_t bucket = 1; bucket < buckets.size(); ++bucket)
                        if (loads[bucket] < loads[target]) target = bucket;
                    buckets[target].push_back(part);
                    loads[target] += duration_hints.count(part) ? duration_hints[part] : 1;
                }
                auto& selected = buckets[static_cast<std::size_t>(options.shard_index - 1)];
                std::sort(selected.begin(), selected.end());
                if (selected.empty()) {
                    console::error("shard " + std::to_string(options.shard_index) + "/" +
                                   std::to_string(options.shard_total) + " selects no test tasks");
                    return 1;
                }
                sharded_roots.insert(sharded_roots.end(), selected.begin(), selected.end());
            } else {
                sharded_roots.push_back(root_name);
            }
        }
        resolved_roots = std::move(sharded_roots);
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
        options.all_projects || !options.project_filters.empty() || options.profile ||
        options.audit_inputs || options.audit_outputs || options.infer_inputs ||
        options.distributed || !options.coordinator_url.empty();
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
            task.inputs.empty() && task.outputs.empty() && !task.cache && !task.persistent &&
            task.services.empty() && task.args.empty() &&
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

    std::vector<int> critical_depth(graph.nodes.size(), 0);
    for (auto it = graph.topo_order.rbegin(); it != graph.topo_order.rend(); ++it) {
        const int idx = *it;
        const auto& gnode = graph.nodes[static_cast<std::size_t>(idx)];
        for (const auto& dependent : gnode.dependents) {
            auto found_dep = graph.index.find(dependent);
            if (found_dep != graph.index.end())
                critical_depth[static_cast<std::size_t>(idx)] = std::max(
                    critical_depth[static_cast<std::size_t>(idx)],
                    1 + critical_depth[static_cast<std::size_t>(found_dep->second)]);
        }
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
    const int workers = options.workers > 0 ? options.workers
        : (config.task_workers > 0 ? config.task_workers
                                   : std::max(1, static_cast<int>(std::thread::hardware_concurrency())));
    const int cpu_budget = config.task_cpu_budget > 0 ? config.task_cpu_budget : workers;
    const long long memory_budget = config.task_memory_budget_mb;
    std::map<std::string, long long> named_capacity = config.resource_capacities;
    for (const auto& item : config.workspace_resource_capacities)
        named_capacity[item.first] = item.second;
    Runner runner(root, std::move(config), options, resolve_self_executable(self_executable),
                  cache_root, shared_cache, namespace_id, max_bytes, cache_runtime);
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
        bool waiting = false;
        bool reconsider_pending = false;
        std::string wait_kind;
        std::string wait_name;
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
    std::map<std::string, std::vector<int>> wait_exclusive;
    std::map<std::string, std::vector<int>> wait_named;
    std::vector<int> wait_cpu;
    std::vector<int> wait_memory;
    long long scheduler_heap_ops = 0;
    long long scheduler_blocked_enqueues = 0;
    long long scheduler_wakeups = 0;
    long long scheduler_reconsiderations = 0;
    long long scheduler_loop_iterations = 0;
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

    std::vector<long long> node_score(static_cast<std::size_t>(node_count), 0);
    for (int i = 0; i < node_count; ++i) {
        const auto& def = *graph.nodes[static_cast<std::size_t>(i)].definition;
        const long long hint = duration_hints.count(def.name) ? duration_hints.at(def.name) : 0;
        node_score[static_cast<std::size_t>(i)] = hint * 1000000 +
            def.resources.memory_mb * 10000 +
            static_cast<long long>(def.resources.cpu) * 1000 +
            static_cast<long long>(critical_depth[static_cast<std::size_t>(i)]);
    }
    auto ready_less = [&](int a, int b) {
        const long long sa = node_score[static_cast<std::size_t>(a)];
        const long long sb = node_score[static_cast<std::size_t>(b)];
        if (sa != sb) return sa < sb;
        return a < b;
    };
    auto push_ready = [&](int idx) {
        ready_queue.push_back(idx);
        std::push_heap(ready_queue.begin(), ready_queue.end(), ready_less);
        ++scheduler_heap_ops;
    };
    struct WaitHeap {
        std::vector<int> items;
    };
    auto wait_push = [&](std::vector<int>& heap, int idx) {
        heap.push_back(idx);
        std::push_heap(heap.begin(), heap.end(), ready_less);
        ++scheduler_heap_ops;
    };
    auto wait_pop = [&](std::vector<int>& heap) -> int {
        if (heap.empty()) return -1;
        std::pop_heap(heap.begin(), heap.end(), ready_less);
        const int idx = heap.back();
        heap.pop_back();
        ++scheduler_heap_ops;
        return idx;
    };
    auto valid_waiter = [&](int idx, const std::string& kind, const std::string& name) {
        const auto& rt = runtime[static_cast<std::size_t>(idx)];
        return rt.state == 1 && rt.waiting && rt.wait_kind == kind &&
               (kind == "cpu" || kind == "memory" || rt.wait_name == name);
    };
    auto clean_wait_heap = [&](std::vector<int>& heap, const std::string& kind,
                               const std::string& name) {
        while (!heap.empty()) {
            const int idx = heap.front();
            if (valid_waiter(idx, kind, name)) return idx;
            wait_pop(heap);
        }
        return -1;
    };
    auto take_waiter = [&](std::vector<int>& heap, const std::string& kind,
                           const std::string& name) -> int {
        while (!heap.empty()) {
            const int idx = wait_pop(heap);
            if (valid_waiter(idx, kind, name)) return idx;
        }
        return -1;
    };
    auto wake_waiter = [&](std::vector<int>& heap, const std::string& kind,
                           const std::string& name) -> bool {
        const int idx = take_waiter(heap, kind, name);
        if (idx < 0) return false;
        auto& rt = runtime[static_cast<std::size_t>(idx)];
        rt.waiting = false;
        rt.reconsider_pending = true;
        rt.wait_kind.clear();
        rt.wait_name.clear();
        push_ready(idx);
        ++scheduler_wakeups;
        return true;
    };
    auto first_blocker = [&](int idx) -> std::pair<std::string, std::string> {
        const auto& rt = runtime[static_cast<std::size_t>(idx)];
        (void)rt;
        const auto& def = *graph.nodes[static_cast<std::size_t>(idx)].definition;
        for (const auto& name : def.exclusive_resources) {
            const auto cap = named_capacity.find(name);
            const long long capacity = cap == named_capacity.end() ? 1 : cap->second;
            if (capacity < 1 || active_exclusive.count(name) || (used_named[name] > 0))
                return {"exclusive", name};
        }
        for (const auto& item : def.resources.named) {
            if (active_exclusive.count(item.first)) return {"named", item.first};
            const auto cap = named_capacity.find(item.first);
            const long long capacity = cap == named_capacity.end() ? 0 : cap->second;
            if (used_named[item.first] + item.second > capacity) return {"named", item.first};
        }
        const long long memory = def.resources.memory_mb;
        if (memory_budget > 0 && running > 0 && used_memory + memory > memory_budget)
            return {"memory", {}};
        const int cpu = def.resources.cpu;
        if (running > 0 && used_cpu + cpu > cpu_budget) return {"cpu", {}};
        return {"", {}};
    };
    auto block_ready_task = [&](int idx, const std::pair<std::string, std::string>& blocker) {
        auto& rt = runtime[static_cast<std::size_t>(idx)];
        rt.state = 1;
        rt.waiting = true;
        rt.wait_kind = blocker.first;
        rt.wait_name = blocker.second;
        ++scheduler_blocked_enqueues;
        if (blocker.first == "exclusive") wait_push(wait_exclusive[blocker.second], idx);
        else if (blocker.first == "named") wait_push(wait_named[blocker.second], idx);
        else if (blocker.first == "memory") wait_push(wait_memory, idx);
        else if (blocker.first == "cpu") wait_push(wait_cpu, idx);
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
        std::make_heap(ready_queue.begin(), ready_queue.end(), ready_less);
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
        ++scheduler_loop_iterations;
        std::map<std::string, long long> freed_named_amount;
        std::set<std::string> freed_exclusive;
        int freed_slots = 0;
        while (!completion_queue.empty()) {
            const int idx = completion_queue.front();
            completion_queue.pop_front();
            auto& rt = runtime[static_cast<std::size_t>(idx)];
            const auto& def = *graph.nodes[static_cast<std::size_t>(idx)].definition;
            rt.state = 3;
            rt.report.finished_ms = elapsed_ms(run_start);
            --running;
            ++freed_slots;
            used_cpu -= def.resources.cpu;
            used_memory -= def.resources.memory_mb;
            for (const auto& item : def.resources.named) {
                freed_named_amount[item.first] += item.second;
                auto found = used_named.find(item.first);
                if (found != used_named.end()) found->second -= item.second;
            }
            for (const auto& name : def.exclusive_resources) {
                freed_exclusive.insert(name);
                active_exclusive.erase(name);
                auto found = used_named.find(name);
                if (found != used_named.end()) found->second -= 1;
            }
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
                        push_ready(dep_idx);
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
        // Wake only tasks waiting for a resource that was actually released.
        // This avoids reconsidering every blocked task on every completion.
        if (freed_slots > 0) {
            for (const auto& name : freed_exclusive) {
                auto wait_it = wait_exclusive.find(name);
                if (wait_it != wait_exclusive.end()) {
                    wake_waiter(wait_it->second, "exclusive", name);
                    if (wait_it->second.empty()) wait_exclusive.erase(wait_it);
                }
                auto named_it = wait_named.find(name);
                if (named_it != wait_named.end()) {
                    if (wake_waiter(named_it->second, "named", name) &&
                        named_it->second.empty())
                        wait_named.erase(named_it);
                }
            }
            for (const auto& item : freed_named_amount) {
                auto named_it = wait_named.find(item.first);
                if (named_it != wait_named.end()) {
                    for (long long amount = 0; amount < item.second; ++amount) {
                        if (!wake_waiter(named_it->second, "named", item.first)) break;
                    }
                    if (named_it->second.empty()) wait_named.erase(named_it);
                }
                auto wait_it = wait_exclusive.find(item.first);
                if (wait_it != wait_exclusive.end()) {
                    wake_waiter(wait_it->second, "exclusive", item.first);
                    if (wait_it->second.empty()) wait_exclusive.erase(wait_it);
                }
            }
            int slots = std::min(freed_slots, workers - running);
            while (slots > 0) {
                const int cpu_top = clean_wait_heap(wait_cpu, "cpu", {});
                const int memory_top = clean_wait_heap(wait_memory, "memory", {});
                if (cpu_top < 0 && memory_top < 0) break;
                bool pick_cpu = memory_top < 0;
                if (cpu_top >= 0 && memory_top >= 0) {
                    pick_cpu = node_score[static_cast<std::size_t>(cpu_top)] >=
                               node_score[static_cast<std::size_t>(memory_top)];
                }
                if (pick_cpu) wake_waiter(wait_cpu, "cpu", {});
                else wake_waiter(wait_memory, "memory", {});
                --slots;
            }
        }
        if (build_cancel::requested()) cancelled_state = true;

        if (!cancelled_state && !fail_fast_stop) {
            while (running < workers && !ready_queue.empty()) {
                int chosen = -1;
                while (!ready_queue.empty()) {
                    std::pop_heap(ready_queue.begin(), ready_queue.end(), ready_less);
                    const int idx = ready_queue.back();
                    ready_queue.pop_back();
                    ++scheduler_heap_ops;
                    auto& rt = runtime[static_cast<std::size_t>(idx)];
                    if (rt.state != 1 || rt.waiting) continue;
                    if (rt.reconsider_pending) {
                        ++scheduler_reconsiderations;
                        rt.reconsider_pending = false;
                    }
                    const auto blocker = first_blocker(idx);
                    if (blocker.first.empty()) {
                        chosen = idx;
                        break;
                    }
                    block_ready_task(idx, blocker);
                }
                if (chosen < 0) break;
                const int idx = chosen;
                auto& rt = runtime[static_cast<std::size_t>(idx)];
                const auto& def = *graph.nodes[static_cast<std::size_t>(idx)].definition;
                rt.state = 2;
                rt.report.queue_ms = elapsed_ms(rt.ready_time);
                rt.report.started_ms = elapsed_ms(run_start);
                ++running;
                used_cpu += def.resources.cpu;
                used_memory += def.resources.memory_mb;
                for (const auto& item : def.resources.named)
                    used_named[item.first] += item.second;
                for (const auto& name : def.exclusive_resources) {
                    active_exclusive.insert(name);
                    used_named[name] += 1;
                }
                work_queue.push_back(idx);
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
                        push_ready(i);
                        any_ready = true;
                    }
                }
                if (!any_ready) {
                    bool woke = false;
                    for (auto& item : wait_exclusive) {
                        if (wake_waiter(item.second, "exclusive", item.first)) { woke = true; break; }
                    }
                    if (!woke) {
                        for (auto& item : wait_named) {
                            if (wake_waiter(item.second, "named", item.first)) { woke = true; break; }
                        }
                    }
                    if (!woke && wake_waiter(wait_cpu, "cpu", {})) woke = true;
                    if (!woke && wake_waiter(wait_memory, "memory", {})) woke = true;
                    if (woke) continue;
                    fill_remaining(false);
                    if (done_count >= node_count) break;
                }
                continue;
            }
        }
        cv.wait_for(lock, std::chrono::milliseconds(25));
    }

    {
        std::lock_guard<std::mutex> lock(mutex);
        stop_workers = true;
        work_queue.clear();
    }
    cv.notify_all();
    for (auto& thread : threads) if (thread.joinable()) thread.join();
    std::string service_failure;
    const bool service_ok = runner.check_service_failures(service_failure);
    if (!service_ok) {
        if (!options.json)
            std::cerr << console::dim("nift: " + service_failure) << "\n";
        else
            runner.diagnostic(service_failure);
    }
    runner.stop_services();
    runner.save_input_hash_cache();

    std::vector<TaskReport> reports;
    reports.reserve(graph.topo_order.size());
    for (int idx : graph.topo_order)
        reports.push_back(runtime[static_cast<std::size_t>(idx)].report);
    json::Document test_report_summaries = json::Document::make_array();
    bool test_aggregation_error = false;
    std::string test_aggregation_message;
    (void)aggregate_test_reports(root, runner.config(), reports, test_report_summaries,
                                 test_aggregation_error, test_aggregation_message);
    if (options.shard_total == 0) {
        for (const auto& report : reports) {
            if (report.status == "executed" || report.status == "failed" ||
                report.status == "cache-hit" || report.status == "up-to-date") {
                if (report.execute_ms > 0)
                    duration_hints[report.task] = report.execute_ms;
                else if (report.duration_ms > 0 && !duration_hints.count(report.task))
                    duration_hints[report.task] = report.duration_ms;
            }
        }
        save_duration_hints();
    }
    bool all_success = true;
    for (const auto& report : reports) if (!report.success) { all_success = false; break; }
    if (test_aggregation_error) {
        all_success = false;
        if (first_failure_exit == 0) first_failure_exit = 1;
    }
    if (!service_ok && !cancelled_state) {
        all_success = false;
        if (first_failure_exit == 0) first_failure_exit = 1;
    }
    if (max_bytes > 0 && !options.dry_run && all_success && !cancelled_state) {
        std::error_code cache_ec;
        if (fs::exists(runner.cache().root(), cache_ec)) {
            std::string prune_error;
            const auto prune_result = runner.cache().prune(
                max_bytes, false, prune_error,
                [] { return build_cancel::active() && build_cancel::requested(); },
                true);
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
            if (!test_report_summaries.array.empty()) single["test_reports"] = test_report_summaries;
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
            if (!test_report_summaries.array.empty()) d["test_reports"] = test_report_summaries;
            if (test_aggregation_error && !test_aggregation_message.empty())
                d["test_report_error"] = test_aggregation_message;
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
        if (test_aggregation_error && !test_aggregation_message.empty())
            console::error(test_aggregation_message);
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
            {
                json::Document sched = json::Document::make_object();
                sched["loop_iterations"] = static_cast<double>(scheduler_loop_iterations);
                sched["heap_operations"] = static_cast<double>(scheduler_heap_ops);
                sched["blocked_enqueues"] = static_cast<double>(scheduler_blocked_enqueues);
                sched["wakeups"] = static_cast<double>(scheduler_wakeups);
                sched["blocked_reconsiderations"] =
                    static_cast<double>(scheduler_reconsiderations);
                profile["scheduler"] = sched;
            }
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

namespace {

std::string watch_path_signature(const fs::path& path) {
#ifndef _WIN32
    struct stat info {};
    if (::stat(path.c_str(), &info) != 0) return "missing";
#ifdef __APPLE__
    const auto& mtime = info.st_mtimespec;
    const auto& ctime = info.st_ctimespec;
#else
    const auto& mtime = info.st_mtim;
    const auto& ctime = info.st_ctim;
#endif
    return std::to_string(info.st_size) + ":" + std::to_string(mtime.tv_sec) + ":" +
           std::to_string(mtime.tv_nsec) + ":" + std::to_string(ctime.tv_sec) + ":" +
           std::to_string(ctime.tv_nsec) + ":" + std::to_string(info.st_mode);
#else
    std::error_code ec;
    const auto status = fs::symlink_status(path, ec);
    if (ec) return "missing";
    if (fs::is_symlink(status)) {
        std::error_code link_ec;
        return "symlink:" + fs::read_symlink(path, link_ec).generic_string();
    }
    if (!fs::is_regular_file(status)) return "dir";
    const auto size = fs::file_size(path, ec);
    const auto mtime = fs::last_write_time(path, ec);
    return std::to_string(size) + ":" +
           std::to_string(std::chrono::duration_cast<std::chrono::nanoseconds>(
               mtime.time_since_epoch()).count());
#endif
}

std::string watch_static_prefix(const std::string& pattern) {
    std::size_t start = 0;
    std::string prefix;
    while (start <= pattern.size()) {
        const std::size_t slash = pattern.find('/', start);
        const std::size_t end = slash == std::string::npos ? pattern.size() : slash;
        const std::string segment = pattern.substr(start, end - start);
        if (segment.find_first_of("*?") != std::string::npos) break;
        if (!prefix.empty()) prefix.push_back('/');
        prefix += segment;
        if (slash == std::string::npos) break;
        start = slash + 1;
    }
    return prefix;
}

bool watch_path_within(const fs::path& path, const fs::path& base) {
    if (base.empty()) return false;
    std::error_code ec;
    fs::path absolute_path = fs::absolute(path, ec);
    if (ec) absolute_path = path;
    absolute_path = absolute_path.lexically_normal();
    fs::path absolute_base = fs::absolute(base, ec);
    if (ec) absolute_base = base;
    absolute_base = absolute_base.lexically_normal();
    const std::string p = absolute_path.generic_string();
    std::string b = absolute_base.generic_string();
    if (p == b) return true;
    if (!b.empty() && b.back() != '/') b.push_back('/');
    return p.rfind(b, 0) == 0;
}

void scan_watch_patterns(const fs::path& root, const std::vector<std::string>& patterns,
                         const fs::path& cache_root, const Config& config,
                         const std::string& key_prefix, std::map<std::string, std::string>& snapshot,
                         const std::vector<std::string>* flattened_outputs = nullptr,
                         std::vector<fs::path>* watch_extra = nullptr) {
    std::vector<std::string> local_outputs;
    const std::vector<std::string>* outputs = flattened_outputs;
    if (outputs == nullptr) {
        for (const auto& entry : config.tasks)
            local_outputs.insert(local_outputs.end(), entry.second.outputs.begin(),
                                 entry.second.outputs.end());
        outputs = &local_outputs;
    }
    auto owned_output = [&](const std::string& relative) {
        return output_path_allowed(*outputs, relative);
    };
    auto add_file = [&](const fs::path& path, const std::string& relative) {
        if (is_private_task_path(relative)) return;
        if (watch_path_within(path, cache_root)) return;
        if (owned_output(relative)) return;
        snapshot[key_prefix + encoded_component(relative)] = watch_path_signature(path);
        if (watch_extra != nullptr) {
            std::error_code link_ec;
            if (fs::is_symlink(fs::symlink_status(path, link_ec)) && !link_ec) {
                std::error_code target_ec;
                const fs::path target = fs::weakly_canonical(path, target_ec);
                if (!target_ec && target.has_parent_path())
                    watch_extra->push_back(target.parent_path());
            }
        }
    };
    std::error_code ec;
    for (const auto& raw_pattern : patterns) {
        if (raw_pattern.empty() || raw_pattern.front() == '!') continue;
        if (!pattern_has_wildcard(raw_pattern)) {
            const fs::path exact = root / raw_pattern;
            const auto status = fs::symlink_status(exact, ec);
            if (ec || !fs::exists(status)) continue;
            if (fs::is_directory(status) && !fs::is_symlink(status)) {
                fs::recursive_directory_iterator it(exact, fs::directory_options::skip_permission_denied, ec), end;
                for (; !ec && it != end; it.increment(ec)) {
                    const auto entry_status = it->symlink_status(ec);
                    const std::string name = it->path().filename().string();
                    if (fs::is_directory(entry_status) && !fs::is_symlink(entry_status) &&
                        (name == ".nift" || name == ".git" || name == "node_modules")) {
                        it.disable_recursion_pending();
                        continue;
                    }
                    if (fs::is_directory(entry_status) && !fs::is_symlink(entry_status)) continue;
                    const std::string relative = it->path().lexically_relative(root).generic_string();
                    if (path_is_excluded(patterns, relative)) continue;
                    add_file(it->path(), relative);
                }
                ec.clear();
            } else {
                add_file(exact, raw_pattern);
            }
            continue;
        }
        const std::string prefix = watch_static_prefix(raw_pattern);
        const fs::path base = prefix.empty() ? root : (root / prefix);
        if (!fs::exists(base, ec) || !fs::is_directory(base, ec)) continue;
        fs::recursive_directory_iterator it(base, fs::directory_options::skip_permission_denied, ec), end;
        for (; !ec && it != end; it.increment(ec)) {
            const auto entry_status = it->symlink_status(ec);
            const std::string name = it->path().filename().string();
            if (fs::is_directory(entry_status) && !fs::is_symlink(entry_status) &&
                (name == ".nift" || name == ".git" || name == "node_modules")) {
                it.disable_recursion_pending();
                continue;
            }
            if (fs::is_directory(entry_status) && !fs::is_symlink(entry_status)) continue;
            const std::string relative = it->path().lexically_relative(root).generic_string();
            if (!match_relative_pattern(raw_pattern, relative)) continue;
            if (path_is_excluded(patterns, relative)) continue;
            add_file(it->path(), relative);
        }
        ec.clear();
    }
}

bool build_watch_snapshot(const fs::path& root, const RunOptions& options,
                          std::map<std::string, std::string>& snapshot, std::size_t& watched_files,
                          std::string& error,
                          std::vector<fs::path>* watch_extra = nullptr) {
    snapshot.clear();
    watched_files = 0;
    Config config;
    if (!project_read::load_config(root, config, error)) return false;
    if (!expand_workspace_tasks(root, config, error)) return false;
    if (!expand_dynamic_tasks(root, config, error)) return false;
    std::vector<std::string> roots;
    if (!resolve_requested_roots(config, options, roots, error)) return false;
    if (roots.empty()) {
        error = "watch requires at least one task";
        return false;
    }
    GraphResult graph = build_graph(config, roots, options.forwarded);
    if (!graph.ok) {
        error = graph.error;
        return false;
    }
    const fs::path cache_root = root / ".nift" / "task-cache";
    std::vector<std::string> flattened_outputs;
    for (const auto& entry : config.tasks)
        flattened_outputs.insert(flattened_outputs.end(), entry.second.outputs.begin(),
                                 entry.second.outputs.end());
    {
        // Shared scan patterns are common across many tasks; scan each exact
        // pattern set once per snapshot instead of once per task.
        std::set<std::vector<std::string>> scanned_pattern_sets;
        std::set<std::string> scanned_external_refs;
        for (const auto& node : graph.nodes) {
            const TaskDefinition& task = *node.definition;
            if (scanned_pattern_sets.insert(task.inputs).second)
                scan_watch_patterns(root, task.inputs, cache_root, config, "input:", snapshot,
                                    &flattened_outputs);
            for (const auto& ref : task.external_inputs) {
                if (!scanned_external_refs.insert(ref).second) continue;
            const auto found = config.external_inputs.find(ref);
            if (found == config.external_inputs.end()) continue;
            const ExternalInputDefinition& def = found->second;
            std::string resolved = def.path;
            for (;;) {
                const std::size_t begin = resolved.find("${");
                if (begin == std::string::npos) break;
                const std::size_t close = resolved.find('}', begin + 2);
                if (close == std::string::npos) break;
                const std::string name = resolved.substr(begin + 2, close - begin - 2);
                const char* value = std::getenv(name.c_str());
                if (value == nullptr) {
                    error = "external input '" + ref + "' references unset environment variable '" +
                            name + "'";
                    return false;
                }
                resolved.replace(begin, close - begin + 1, value);
            }
            fs::path external_root(resolved);
            if (external_root.is_relative()) external_root = root / external_root;
            external_root = external_root.lexically_normal();
            if (watch_extra != nullptr) watch_extra->push_back(external_root);
            std::error_code ec;
            if (!fs::exists(external_root, ec)) {
                snapshot[make_cache_key({"external", ref, "<missing>"})] = "missing";
                continue;
            }
            if (!fs::is_directory(external_root, ec)) {
                snapshot[make_cache_key({"external", ref,
                                         external_root.filename().generic_string()})] =
                    watch_path_signature(external_root);
                continue;
            }
            std::vector<std::string> patterns = def.inputs;
            if (patterns.empty()) patterns.push_back("**");
            scan_watch_patterns(external_root, patterns, fs::path(), config,
                                make_cache_key({"external", ref}), snapshot, &flattened_outputs,
                                watch_extra);
            }
        }
    }
    // Always watch configuration and project metadata files.
    std::vector<std::string> metadata = {".nift/config.json"};
    for (const auto& project : config.workspace_projects)
        if (!project.metadata_file.empty()) metadata.push_back(project.metadata_file);
    for (const char* name : {"package.json", "pnpm-workspace.yaml", "package-lock.json",
                             "pnpm-lock.yaml", "yarn.lock", "bun.lockb", "bun.lock",
                             "Cargo.toml", "Cargo.lock", "pyproject.toml", "uv.lock",
                             "go.work", "go.sum", "CMakeLists.txt", "pom.xml",
                             "build.gradle", "build.gradle.kts", "build.sbt"}) {
        const fs::path candidate = root / name;
        std::error_code ec;
        if (fs::exists(candidate, ec)) metadata.push_back(name);
    }
    for (const auto& file : metadata) {
        const fs::path path = root / file;
        std::error_code ec;
        if (fs::exists(path, ec)) snapshot[make_cache_key({"meta", file})] = watch_path_signature(path);
    }
    watched_files = snapshot.size();
    return true;
}

std::vector<std::string> rewrite_watch_child_args(int argc, char** argv) {
    static const std::set<std::string> value_options = {
        "--jobs", "--workers", "--cache-dir", "--project", "--projects", "--base", "--head",
        "--changed-files", "--trace", "--watch-interval-ms", "--interval-ms",
        "--watch-debounce-ms", "--debounce-ms", "--watch-max-runs"
    };
    static const std::set<std::string> watch_only = {
        "--watch-interval-ms", "--interval-ms", "--watch-debounce-ms", "--debounce-ms",
        "--watch-max-runs"
    };
    std::vector<std::string> options;
    std::vector<std::string> positionals;
    std::vector<std::string> after_dash;
    bool literal = false;
    for (int i = 2; i < argc; ++i) {
        const std::string token = argv[i];
        if (!literal && token == "--") { literal = true; continue; }
        if (literal) { after_dash.push_back(token); continue; }
        if (!token.empty() && token[0] == '-') {
            std::string option_name = token;
            const std::size_t eq = option_name.find('=');
            if (eq != std::string::npos) option_name = option_name.substr(0, eq);
            const bool takes_value = value_options.count(option_name) != 0 && eq == std::string::npos;
            if (watch_only.count(option_name)) {
                if (takes_value && i + 1 < argc) ++i;
                continue;
            }
            options.push_back(token);
            if (takes_value && i + 1 < argc) options.push_back(argv[++i]);
            continue;
        }
        positionals.push_back(token);
    }
    bool has_roots = false;
    for (std::size_t i = 0; i < options.size(); ++i) {
        if (options[i] == "--roots" || options[i] == "--multi-root" ||
            options[i].rfind("--roots=", 0) == 0)
            has_roots = true;
    }
    std::vector<std::string> out;
    out.push_back("watch");
    for (const auto& option : options) out.push_back(option);
    if (positionals.size() > 1 && !has_roots) out.push_back("--roots");
    for (const auto& item : positionals) out.push_back(item);
    if (!after_dash.empty()) {
        out.push_back("--");
        for (const auto& item : after_dash) out.push_back(item);
    }
    return out;
}

#ifdef __linux__
int refresh_watch_inotify(int fd, const fs::path& root, const fs::path& cache_root,
                          const std::vector<fs::path>& extra_roots = {}) {
    if (fd < 0) return 0;
    int added = 0;
    int limit = 4096;
    if (const char* configured = std::getenv("NIFT_WATCH_MAX_WATCHES")) {
        try { limit = std::max(0, std::stoi(configured)); } catch (...) {}
    }
    bool limit_reached = false;
    auto add_dir = [&](const fs::path& dir) {
        if (limit_reached) return;
        if (added >= limit) { limit_reached = true; return; }
        if (inotify_add_watch(fd, dir.c_str(),
                              IN_MODIFY | IN_ATTRIB | IN_CREATE | IN_DELETE |
                              IN_MOVED_FROM | IN_MOVED_TO | IN_CLOSE_WRITE) >= 0) {
            ++added;
        } else if (errno == ENOSPC || errno == ENOMEM || errno == EACCES ||
                   errno == EPERM || (errno != ENOENT && errno != ENOTDIR)) {
            limit_reached = true;
        }
    };
    auto watch_tree = [&](const fs::path& start_dir) {
        std::error_code ec;
        const auto status = fs::symlink_status(start_dir, ec);
        if (ec || !fs::exists(status)) return;
        fs::path dir = start_dir;
        if (!fs::is_directory(status)) dir = dir.parent_path();
        if (dir.empty()) return;
        add_dir(dir);
        if (limit_reached) return;
        for (fs::recursive_directory_iterator it(dir, fs::directory_options::skip_permission_denied, ec), end;
             !ec && it != end; it.increment(ec)) {
            if (!it->is_directory(ec)) continue;
            const fs::path& child = it->path();
            if (!cache_root.empty() && watch_path_within(child, cache_root)) {
                it.disable_recursion_pending();
                continue;
            }
            const std::string name = child.filename().string();
            if (name == ".nift") {
                // Watch each .nift metadata directory itself (root config and
                // nested workspace project.json) for configuration changes, but
                // do not follow internal task-state writes (they are not
                // watched inputs and would otherwise trigger rescan storms).
                add_dir(child);
                it.disable_recursion_pending();
                continue;
            }
            if (name == ".git" || name == "node_modules" || name == ".build") {
                it.disable_recursion_pending();
                continue;
            }
            add_dir(child);
            if (limit_reached) break;
        }
    };
    watch_tree(root);
    for (const auto& extra : extra_roots) {
        if (extra.empty()) continue;
        fs::path current = extra;
        std::error_code ec;
        while (!current.empty() && !fs::exists(current, ec)) {
            const fs::path parent = current.parent_path();
            if (parent.empty() || parent == current) { current.clear(); break; }
            current = parent;
        }
        if (!current.empty()) watch_tree(current);
        if (limit_reached) break;
    }
    return limit_reached ? -1 : added;
}

int setup_watch_inotify(const fs::path& root, const fs::path& cache_root,
                        const std::vector<fs::path>& extra_roots = {}) {
    const char* polling = std::getenv("NIFT_WATCH_POLL");
    if (polling != nullptr && *polling && std::string(polling) != "0") return -1;
    const int fd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    if (fd < 0) return -1;
    if (refresh_watch_inotify(fd, root, cache_root, extra_roots) <= 0) {
        close(fd);
        return -1;
    }
    return fd;
}

bool wait_watch_event(int fd, long long interval_ms, bool& overflow) {
    overflow = false;
    if (fd < 0) {
        build_cancel::interruptible_sleep_ms(interval_ms);
        return true;
    }
    const auto start = std::chrono::steady_clock::now();
    char buffer[4096];
    while (!build_cancel::requested()) {
        const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - start).count();
        if (elapsed >= interval_ms) return false;
        const int remaining = static_cast<int>(std::min<long long>(100, interval_ms - elapsed));
        struct pollfd pfd{fd, POLLIN, 0};
        const int ready = ::poll(&pfd, 1, remaining);
        if (ready > 0 && (pfd.revents & POLLIN)) {
            for (;;) {
                const ssize_t length = ::read(fd, buffer, sizeof(buffer));
                if (length <= 0) break;
                std::size_t offset = 0;
                while (offset + sizeof(struct inotify_event) <= static_cast<std::size_t>(length)) {
                    const auto* event = reinterpret_cast<const struct inotify_event*>(buffer + offset);
                    if (event->mask & IN_Q_OVERFLOW) overflow = true;
                    offset += sizeof(struct inotify_event) + event->len;
                }
            }
            return true;
        }
    }
    return true;
}
#endif

} // namespace

int run_watch_command(int argc, char** argv, const char* self_executable) {
    build_cancel::Scope cancel_scope;
    const fs::path root = find_project_root(true);
    if (root.empty()) {
        console::error("not a Nift project (no .nift/config.json found from " +
                       fs::current_path().generic_string() + ")");
        return 1;
    }
    Config config;
    std::string error;
    if (!project_read::load_config(root, config, error)) {
        console::error(error);
        return 1;
    }
    RunOptions options;
    bool want_help = false;
    if (!parse_run_options(argc, argv, 2, config, options, error, want_help)) {
        console::error(error);
        return 1;
    }
    if (want_help) {
        std::cout << "Usage: nift watch [options] <task> [task...]\n"
                  << "Options: task options plus --watch-interval-ms N --watch-debounce-ms N\n"
                  << "         --watch-max-runs N (0 = unlimited; useful for tests)\n";
        return 0;
    }
    auto child_args = rewrite_watch_child_args(argc, argv);
#ifndef _WIN32
    const char* previous_watch_services = std::getenv("NIFT_WATCH_SERVICES");
    const std::string saved_watch_services = previous_watch_services ? previous_watch_services : "";
    const bool had_watch_services = previous_watch_services != nullptr;
    ::setenv("NIFT_WATCH_SERVICES", "1", 1);
    struct WatchServicesGuard {
        fs::path root;
        bool had_previous = false;
        std::string previous;
        ~WatchServicesGuard() {
            stop_watch_services_for_root(root);
            if (had_previous) ::setenv("NIFT_WATCH_SERVICES", previous.c_str(), 1);
            else ::unsetenv("NIFT_WATCH_SERVICES");
        }
    } watch_services_guard{root, had_watch_services, saved_watch_services};
#endif
    auto run_cycle = [&]() -> int {
        std::vector<char*> raw;
        raw.reserve(child_args.size() + 1);
        raw.push_back(argv[0] ? argv[0] : const_cast<char*>("nift"));
        for (auto& item : child_args) raw.push_back(const_cast<char*>(item.c_str()));
        return run_tasks_command(static_cast<int>(raw.size()), raw.data(), self_executable);
    };
    std::map<std::string, std::string> baseline;
    std::size_t watched = 0;
    std::vector<fs::path> watch_extra_roots;
    if (!build_watch_snapshot(root, options, baseline, watched, error, &watch_extra_roots)) {
        console::error(error);
        return 1;
    }
#ifdef __linux__
    const fs::path cache_root = root / ".nift" / "task-cache";
    const int watch_fd = setup_watch_inotify(root, cache_root, watch_extra_roots);
#else
    const int watch_fd = -1;
    (void)watch_fd;
#endif
    int last_exit = run_cycle();
    long long runs = 1;
    if (last_exit == 130 || last_exit == 143) {
#ifdef __linux__
        if (watch_fd >= 0) close(watch_fd);
#endif
        return last_exit;
    }
    if (options.watch_max_runs > 0 && runs >= options.watch_max_runs) {
#ifdef __linux__
        if (watch_fd >= 0) close(watch_fd);
#endif
        return last_exit;
    }
    if (!options.json)
        std::cerr << console::dim("nift: watching " + std::to_string(watched) +
                                  " files; press Ctrl-C to stop") << "\n";
    [[maybe_unused]] bool polling_fallback = watch_fd < 0;
    [[maybe_unused]] bool force_scan = true;
    while (!build_cancel::requested()) {
        bool overflow = false;
        bool event_due = true;
#ifdef __linux__
        if (polling_fallback) {
            if (!build_cancel::interruptible_sleep_ms(options.watch_interval_ms)) break;
            event_due = true;
        } else if (force_scan) {
            force_scan = false;
            event_due = true;
        } else {
            event_due = wait_watch_event(watch_fd, options.watch_interval_ms, overflow);
        }
#else
        if (!build_cancel::interruptible_sleep_ms(options.watch_interval_ms)) break;
        event_due = true;
#endif
        if (!event_due && !overflow) continue;
#ifdef __linux__
        if (watch_fd >= 0) {
            const fs::path watch_cache_root = root / ".nift" / "task-cache";
            if (refresh_watch_inotify(watch_fd, root, watch_cache_root, watch_extra_roots) < 0) {
                polling_fallback = true;
                if (!options.json)
                    std::cerr << console::dim("nift: inotify watch limit reached; continuing with periodic reconciliation") << "\n";
            }
        }
#endif
        std::map<std::string, std::string> current;
        std::size_t current_count = 0;
        std::string snapshot_error;
        if (!build_watch_snapshot(root, options, current, current_count, snapshot_error,
                                  &watch_extra_roots)) {
            // Invalid mid-edit configuration: wait for another change and retry.
            continue;
        }
        if (current == baseline) continue;
        if (options.watch_debounce_ms > 0 &&
            !build_cancel::interruptible_sleep_ms(options.watch_debounce_ms))
            break;
        std::map<std::string, std::string> settled;
        std::size_t settled_count = 0;
        if (!build_watch_snapshot(root, options, settled, settled_count, snapshot_error,
                                  &watch_extra_roots))
            continue;
        // Baseline remains the exact input state seen before executing. Any
        // change arriving during execution, including files in newly created
        // directories, is rechecked by force_scan on the next iteration.
        baseline = std::move(settled);
        if (!options.json)
            std::cerr << console::dim("nift: change detected; rerunning tasks") << "\n";
        last_exit = run_cycle();
        ++runs;
        force_scan = true;
        if (last_exit == 130 || last_exit == 143) return last_exit;
        if (options.watch_max_runs > 0 && runs >= options.watch_max_runs) {
#ifdef __linux__
            if (watch_fd >= 0) close(watch_fd);
#endif
            return last_exit;
        }
    }
#ifdef __linux__
    if (watch_fd >= 0) close(watch_fd);
#endif
    return build_cancel::requested() ? build_cancel::exit_code() : last_exit;
}

int run_projects_command(int argc, char** argv) {
    const fs::path root = find_project_root(true);
    if (root.empty()) {
        console::error("not a Nift project (no .nift/config.json found)");
        return 1;
    }
    Config config;
    std::string error;
    if (!project_read::load_config(root, config, error) ||
        !expand_workspace_tasks(root, config, error) ||
        !expand_dynamic_tasks(root, config, error)) {
        console::error(error);
        return 1;
    }
    RunOptions options;
    bool want_help = false;
    if (!parse_run_options(argc, argv, 2, config, options, error, want_help)) {
        console::error(error);
        return 1;
    }
    (void)want_help;
    if (!options.roots.empty()) {
        console::error("projects does not accept task names; use --project/--projects");
        return 1;
    }
    std::vector<std::string> changed_files;
    std::set<std::string> affected_tasks;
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
        affected_tasks = compute_affected_set(config, changed_files);
    }
    struct ProjectView {
        std::string id;
        std::string path;
        std::string visibility;
        std::vector<std::string> tags;
        std::vector<std::string> dependencies;
        std::vector<std::string> dependants;
        std::vector<std::string> tasks;
        std::string metadata_file;
    };
    std::vector<ProjectView> views;
    if (config.workspace_projects.empty()) {
        ProjectView view;
        view.id = "root";
        view.path = ".";
        view.visibility = "public";
        view.metadata_file = ".nift/config.json";
        for (const auto& entry : config.tasks) view.tasks.push_back(entry.first);
        views.push_back(view);
    } else {
        std::unordered_map<std::string, std::vector<std::string>> tasks_by_project;
        for (const auto& entry : config.tasks)
            if (!entry.second.project_id.empty())
                tasks_by_project[entry.second.project_id].push_back(entry.first);
        for (const auto& project : config.workspace_projects) {
            ProjectView view;
            view.id = project.id;
            view.path = project.path;
            view.visibility = project.visibility;
            view.tags = project.tags;
            view.dependencies = project.dependency_ids;
            view.metadata_file = project.metadata_file;
            const auto found_tasks = tasks_by_project.find(project.id);
            if (found_tasks != tasks_by_project.end()) view.tasks = found_tasks->second;
            views.push_back(std::move(view));
        }
        std::unordered_map<std::string, std::vector<std::string>> dependants_by_project;
        for (const auto& other : views) {
            std::unordered_set<std::string> seen_dependencies;
            for (const auto& dep : other.dependencies)
                if (seen_dependencies.insert(dep).second)
                    dependants_by_project[dep].push_back(other.id);
        }
        for (auto& view : views) {
            const auto found = dependants_by_project.find(view.id);
            if (found != dependants_by_project.end()) view.dependants = found->second;
        }
    }
    auto selected_by_filter = [&](const ProjectView& view) {
        if (options.all_projects || options.project_filters.empty()) return true;
        for (const auto& filter : options.project_filters) {
            if (filter == view.id || filter == view.path ||
                match_relative_pattern(filter, view.id) ||
                match_relative_pattern(filter, view.path))
                return true;
        }
        return false;
    };
    auto affected_project = [&](const ProjectView& view) {
        if (!options.affected) return true;
        if (view.id == "root" && config.workspace_projects.empty()) return !affected_tasks.empty();
        for (const auto& task : view.tasks)
            if (affected_tasks.count(task)) return true;
        return false;
    };
    if (options.json) {
        json::Document document = json::Document::make_object();
        document["schema_version"] = 2;
        if (options.affected) {
            document["affected"] = true;
            json::Document files = json::Document::make_array();
            for (const auto& file : changed_files) files.push_back(file);
            document["changed_files"] = files;
        }
        json::Document projects = json::Document::make_array();
        for (const auto& view : views) {
            if (!selected_by_filter(view) || !affected_project(view)) continue;
            json::Document item = json::Document::make_object();
            item["id"] = view.id;
            item["path"] = view.path;
            item["visibility"] = view.visibility;
            auto add_array = [&](const char* key, const std::vector<std::string>& values) {
                json::Document array = json::Document::make_array();
                for (const auto& value : values) array.push_back(value);
                item[key] = array;
            };
            add_array("tags", view.tags);
            add_array("dependencies", view.dependencies);
            add_array("dependants", view.dependants);
            add_array("tasks", view.tasks);
            if (!view.metadata_file.empty()) item["metadataFile"] = view.metadata_file;
            projects.push_back(item);
        }
        document["projects"] = projects;
        std::cout << document.dump(2) << "\n";
    } else {
        for (const auto& view : views) {
            if (!selected_by_filter(view) || !affected_project(view)) continue;
            std::cout << view.id << "  " << view.path;
            if (!view.dependencies.empty()) {
                std::cout << " -> ";
                for (std::size_t i = 0; i < view.dependencies.size(); ++i) {
                    if (i) std::cout << ",";
                    std::cout << view.dependencies[i];
                }
            }
            std::cout << "\n";
        }
    }
    return 0;
}

int run_graph_command(int argc, char** argv) {
    const fs::path root = find_project_root(true);
    if (root.empty()) {
        console::error("not a Nift project (no .nift/config.json found)");
        return 1;
    }
    Config config;
    std::string error;
    if (!project_read::load_config(root, config, error) ||
        !expand_workspace_tasks(root, config, error) ||
        !expand_dynamic_tasks(root, config, error)) {
        console::error(error);
        return 1;
    }
    RunOptions options;
    bool want_help = false;
    if (!parse_run_options(argc, argv, 2, config, options, error, want_help)) {
        console::error(error);
        return 1;
    }
    (void)want_help;
    std::vector<std::string> changed_files;
    std::set<std::string> affected_tasks;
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
        affected_tasks = compute_affected_set(config, changed_files);
    }
    std::vector<std::string> roots;
    if (!options.roots.empty()) {
        if (!resolve_requested_roots(config, options, roots, error)) {
            console::error(error);
            return 1;
        }
    } else {
        for (const auto& entry : config.tasks) {
            if (!project_selected(config, options, entry.second)) continue;
            roots.push_back(entry.first);
        }
    }
    if (options.affected) {
        std::vector<std::string> filtered;
        for (const auto& name : roots)
            if (affected_tasks.count(name)) filtered.push_back(name);
        roots = std::move(filtered);
    }
    if (roots.empty()) {
        if (options.json) {
            json::Document document = json::Document::make_object();
            document["schema_version"] = 2;
            document["tasks"] = json::Document::make_array();
            if (options.affected) {
                document["affected"] = true;
                json::Document files = json::Document::make_array();
                for (const auto& file : changed_files) files.push_back(file);
                document["changed_files"] = files;
            }
            std::cout << document.dump(2) << "\n";
        }
        return 0;
    }
    GraphResult graph = build_graph(config, roots, options.forwarded);
    if (!graph.ok) {
        console::error(graph.error);
        return 1;
    }
    if (!options.graph_html_path.empty()) {
        fs::path html_path(options.graph_html_path);
        if (html_path.is_relative()) html_path = root / html_path;
        std::string html = "<!doctype html><html><head><meta charset=\"utf-8\">"
                           "<title>Nift task graph</title><style>body{font-family:system-ui,sans-serif;"
                           "margin:2rem;background:#111;color:#eee}h1{font-size:1.2rem}"
                           "code{color:#9fe}li{margin:.25rem 0}.affected{color:#ffb86c}</style></head><body>"
                           "<h1>Nift task graph</h1><ul id=\"graph\"></ul><script>const graph=";
        json::Document graph_doc = json::Document::make_array();
        for (int index : graph.topo_order) {
            const auto& node = graph.nodes[static_cast<std::size_t>(index)];
            json::Document item = json::Document::make_object();
            item["name"] = node.name;
            json::Document deps = json::Document::make_array();
            for (const auto& dep : node.deps) deps.push_back(dep);
            item["dependsOn"] = deps;
            json::Document dependants = json::Document::make_array();
            for (const auto& dep : node.dependents) dependants.push_back(dep);
            item["dependants"] = dependants;
            item["affected"] = options.affected ? affected_tasks.count(node.name) != 0 : true;
            graph_doc.push_back(item);
        }
        html += graph_doc.dump();
        std::string graph_json = graph_doc.dump();
        std::string escaped_json;
        escaped_json.reserve(graph_json.size());
        for (char c : graph_json) {
            if (c == '<') escaped_json += "\\u003c";
            else if (c == '>') escaped_json += "\\u003e";
            else if (c == '&') escaped_json += "\\u0026";
            else escaped_json.push_back(c);
        }
        html += escaped_json;
        html += ";const list=document.getElementById('graph');"
                "for(const n of graph){const li=document.createElement('li');"
                "if(n.affected)li.className='affected';"
                "const code=document.createElement('code');code.textContent=n.name;"
                "li.appendChild(code);"
                "if(n.dependsOn.length)li.appendChild(document.createTextNode(' -> '+n.dependsOn.join(', ')));"
                "if(n.dependants.length)li.appendChild(document.createTextNode(' (dependants: '+n.dependants.join(', ')+')'));"
                "list.appendChild(li);}"
                "</script></body></html>\n";
        std::error_code html_ec;
        if (!html_path.parent_path().empty())
            fs::create_directories(html_path.parent_path(), html_ec);
        if (!filesystem::write_file(html_path.string(), html)) {
            console::error("cannot write task graph HTML to " + html_path.generic_string());
            return 1;
        }
        if (!options.json) {
            std::cout << "wrote task graph HTML to " << html_path.generic_string() << "\n";
            return 0;
        }
    }
    if (options.json) {
        json::Document document = json::Document::make_object();
        document["schema_version"] = 2;
        if (options.affected) {
            document["affected"] = true;
            json::Document files = json::Document::make_array();
            for (const auto& file : changed_files) files.push_back(file);
            document["changed_files"] = files;
        }
        json::Document tasks = json::Document::make_array();
        for (int index : graph.topo_order) {
            const auto& node = graph.nodes[static_cast<std::size_t>(index)];
            const TaskDefinition& task = *node.definition;
            json::Document item = json::Document::make_object();
            item["name"] = node.name;
            if (!task.project_id.empty()) item["project"] = task.project_id;
            if (task.has_command()) item["command"] = task.command;
            if (task.is_script()) item["script"] = task.script;
            auto add_array = [&](const char* key, const std::vector<std::string>& values) {
                json::Document array = json::Document::make_array();
                for (const auto& value : values) array.push_back(value);
                item[key] = array;
            };
            add_array("dependsOn", node.deps);
            add_array("dependsOnContent", node.content_deps);
            add_array("dependants", node.dependents);
            add_array("inputs", task.inputs);
            add_array("outputs", task.outputs);
            add_array("services", task.services);
            item["cache"] = task.cache;
            item["persistent"] = task.persistent;
            item["affected"] = options.affected ? affected_tasks.count(node.name) != 0 : true;
            tasks.push_back(item);
        }
        document["tasks"] = tasks;
        std::cout << document.dump(2) << "\n";
    } else {
        for (int index : graph.topo_order) {
            const auto& node = graph.nodes[static_cast<std::size_t>(index)];
            std::cout << node.name;
            if (!node.deps.empty()) {
                std::cout << " ->";
                for (const auto& dep : node.deps) std::cout << " " << dep;
            }
            if (!node.dependents.empty()) {
                std::cout << " <-";
                for (const auto& dep : node.dependents) std::cout << " " << dep;
            }
            std::cout << "\n";
        }
    }
    return 0;
}

int run_explain_command(int argc, char** argv, const char* self_executable) {
    std::vector<std::string> args;
    args.push_back("run");
    args.push_back("--dry-run");
    args.push_back("--explain");
    for (int i = 2; i < argc; ++i) args.push_back(argv[i]);
    std::vector<char*> raw;
    raw.reserve(args.size() + 1);
    raw.push_back(argv[0] ? argv[0] : const_cast<char*>("nift"));
    for (auto& item : args) raw.push_back(const_cast<char*>(item.c_str()));
    return run_tasks_command(static_cast<int>(raw.size()), raw.data(), self_executable);
}

namespace {
bool prune_skip_path(const std::string& relative) {
    static const std::set<std::string> skip = {
        ".git", ".nift/tasks", ".nift/task-cache", "node_modules", "__pycache__",
        ".pytest_cache", ".mypy_cache", ".ruff_cache"
    };
    for (const auto& item : skip) {
        if (relative == item || relative.rfind(item + "/", 0) == 0) return true;
        if (relative.find("/" + item + "/") != std::string::npos) return true;
    }
    return false;
}

bool copy_tree_filtered(const fs::path& source, const fs::path& destination,
                        const fs::path& skip_root, std::uint64_t& file_count,
                        std::uint64_t& byte_count, std::string& error) {
    std::error_code ec;
    const auto status = fs::symlink_status(source, ec);
    if (ec) { error = "cannot inspect " + source.generic_string(); return false; }
    if (fs::is_symlink(status)) {
        fs::create_directories(destination.parent_path(), ec);
        const auto target = fs::read_symlink(source, ec);
        if (ec) { error = "cannot read symlink " + source.generic_string(); return false; }
        fs::create_symlink(target, destination, ec);
        if (ec) { error = "cannot copy symlink " + source.generic_string() + ": " + ec.message(); return false; }
        return true;
    }
    if (fs::is_directory(status)) {
        fs::create_directories(destination, ec);
        if (ec) { error = "cannot create directory " + destination.generic_string(); return false; }
        for (fs::directory_iterator it(source, ec), end; !ec && it != end; it.increment(ec)) {
            if (!skip_root.empty() && filesystem::path_within(it->path(), skip_root)) continue;
            const std::string name = it->path().filename().string();
            const std::string relative = it->path().lexically_relative(source).generic_string();
            if (prune_skip_path(relative) || prune_skip_path(name)) continue;
            if (!copy_tree_filtered(it->path(), destination / name, skip_root,
                                    file_count, byte_count, error))
                return false;
        }
        if (ec) { error = "cannot copy directory " + source.generic_string() + ": " + ec.message(); return false; }
        fs::permissions(destination, fs::status(source, ec).permissions(),
                        fs::perm_options::replace, ec);
        return true;
    }
    if (!fs::is_regular_file(status)) return true;
    fs::create_directories(destination.parent_path(), ec);
    fs::copy_file(source, destination, fs::copy_options::overwrite_existing, ec);
    if (ec) { error = "cannot copy " + source.generic_string() + ": " + ec.message(); return false; }
    fs::permissions(destination, fs::status(source, ec).permissions(),
                    fs::perm_options::replace, ec);
    ++file_count;
    const auto size = fs::file_size(destination, ec);
    if (!ec) byte_count += size;
    return true;
}

void collect_workspace_root_patterns(const json::Document& document,
                                     std::vector<std::string>& patterns) {
    auto visit = [&](const json::Document& value, auto& self) -> void {
        if (value.is_string()) {
            const std::string& text = value.string;
            std::size_t position = 0;
            static const std::string root_prefix = "${WORKSPACE_ROOT}/";
            while ((position = text.find(root_prefix, position)) != std::string::npos) {
                std::string rest = text.substr(position + root_prefix.size());
                const std::size_t end = rest.find_first_of("\"");
                if (end != std::string::npos) rest.resize(end);
                if (!rest.empty() &&
                    std::find(patterns.begin(), patterns.end(), rest) == patterns.end())
                    patterns.push_back(rest);
                position += root_prefix.size();
            }
        } else if (value.is_array()) {
            for (const auto& item : value.array) self(item, self);
        } else if (value.is_object()) {
            for (const auto& item : value.object) self(item.second, self);
        }
    };
    visit(document, visit);
}

void copy_workspace_root_pattern(const fs::path& root, const fs::path& out,
                                 const std::string& pattern, std::set<std::string>& copied,
                                 std::uint64_t& file_count, std::uint64_t& byte_count) {
    std::error_code ec;
    if (!pattern_has_wildcard(pattern)) {
        const fs::path source = root / pattern;
        if (!fs::is_regular_file(source, ec) && !fs::is_symlink(source, ec)) return;
        if (!copied.insert(pattern).second) return;
        std::string ignored_error;
        copy_tree_filtered(source, out / pattern, {}, file_count, byte_count, ignored_error);
        return;
    }
    const fs::path base = root;
    for (fs::recursive_directory_iterator it(base, fs::directory_options::skip_permission_denied, ec), end;
         !ec && it != end; it.increment(ec)) {
        const auto status = it->symlink_status(ec);
        if (fs::is_directory(status) && !fs::is_symlink(status)) {
            const std::string name = it->path().filename().string();
            if (name == ".git" || name == ".nift" || name == "node_modules") {
                it.disable_recursion_pending();
                continue;
            }
            continue;
        }
        const std::string relative = it->path().lexically_relative(root).generic_string();
        if (!match_relative_pattern(pattern, relative)) continue;
        if (!copied.insert(relative).second) continue;
        std::string ignored_error;
        copy_tree_filtered(it->path(), out / relative, {}, file_count, byte_count, ignored_error);
    }
}
} // namespace

namespace {
void rewrite_pruned_root_manifests(const fs::path& root, const fs::path& out,
                                   const std::vector<std::string>& selected_paths,
                                   std::vector<std::string>& warnings) {
    (void)root;
    std::error_code ec;
    // JavaScript workspaces + package-lock v2/v3 closure pruning.
    const fs::path package_json = out / "package.json";
    if (fs::is_regular_file(package_json, ec)) {
        json::Document document;
        std::string error;
        if (load_json_file(package_json, document, error) && document.is_object() &&
            document.has("workspaces")) {
            json::Document paths = json::Document::make_array();
            for (const auto& path : selected_paths) paths.push_back(path);
            auto& workspaces = document["workspaces"];
            if (workspaces.is_array()) workspaces = paths;
            else if (workspaces.is_object() && workspaces.has("packages")) workspaces["packages"] = paths;
            save_json_file(package_json, document);
        }
        const fs::path lockfile = out / "package-lock.json";
        if (fs::is_regular_file(lockfile, ec)) {
            json::Document lock;
            std::string lock_error;
            if (load_json_file(lockfile, lock, lock_error) && lock.is_object() &&
                lock.has("packages") && lock["packages"].is_object()) {
                const auto& packages = lock["packages"].object;
                auto find_package = [&](const std::string& key) -> const json::Document* {
                    for (const auto& entry : packages)
                        if (entry.first == key) return &entry.second;
                    return nullptr;
                };
                std::set<std::string> keep;
                std::deque<std::string> pending;
                keep.insert("");
                pending.push_back("");
                for (const auto& path : selected_paths) {
                    keep.insert(path);
                    pending.push_back(path);
                }
                // Include workspace link entries for selected projects.
                for (const auto& entry : packages) {
                    if (!entry.second.is_object() || !entry.second.has("link") ||
                        !entry.second["link"].is_bool() || !entry.second["link"].boolean)
                        continue;
                    if (!entry.second.has("resolved") || !entry.second["resolved"].is_string())
                        continue;
                    const std::string target = entry.second["resolved"].string;
                    if (std::find(selected_paths.begin(), selected_paths.end(), target) !=
                        selected_paths.end()) {
                        keep.insert(entry.first);
                        pending.push_back(entry.first);
                    }
                }
                std::set<std::string> visited;
                while (!pending.empty()) {
                    const std::string key = pending.front();
                    pending.pop_front();
                    if (!visited.insert(key).second) continue;
                    const json::Document* entry = find_package(key);
                    if (entry == nullptr) continue;
                    std::set<std::string> names;
                    for (const char* field : {"dependencies", "devDependencies",
                                              "optionalDependencies", "peerDependencies"}) {
                        if (!entry->is_object() || !entry->has(field) ||
                            !(*entry)[field].is_object()) continue;
                        for (const auto& dep : (*entry)[field].object) names.insert(dep.first);
                    }
                    for (const auto& name : names) {
                        std::vector<std::string> candidates;
                        std::string ancestor = key;
                        while (true) {
                            if (!ancestor.empty() && fs::path(ancestor).filename() != "node_modules")
                                candidates.push_back(ancestor + "/node_modules/" + name);
                            const std::size_t slash = ancestor.rfind('/');
                            if (slash == std::string::npos) break;
                            ancestor = ancestor.substr(0, slash);
                        }
                        candidates.push_back("node_modules/" + name);
                        std::string found_key;
                        for (const auto& candidate : candidates) {
                            if (find_package(candidate) != nullptr) {
                                found_key = candidate;
                                break;
                            }
                        }
                        if (found_key.empty()) {
                            for (const auto& candidate : packages) {
                                const std::string suffix = "/node_modules/" + name;
                                if (candidate.first.size() > suffix.size() &&
                                    candidate.first.compare(candidate.first.size() - suffix.size(),
                                                            suffix.size(), suffix) == 0) {
                                    found_key = candidate.first;
                                    break;
                                }
                            }
                        }
                        if (!found_key.empty() && keep.insert(found_key).second)
                            pending.push_back(found_key);
                    }
                }
                json::Document filtered = json::Document::make_array();
                json::Document kept_packages = json::Document::make_object();
                for (const auto& entry : packages) {
                    if (!keep.count(entry.first)) continue;
                    kept_packages[entry.first] = entry.second;
                }
                lock["packages"] = kept_packages;
                if (lock["packages"].is_object() && lock["packages"].has("") &&
                    lock["packages"][""].is_object() && lock["packages"][""].has("workspaces")) {
                    json::Document paths = json::Document::make_array();
                    for (const auto& path : selected_paths) paths.push_back(path);
                    auto& workspaces = lock["packages"][""]["workspaces"];
                    if (workspaces.is_array()) workspaces = paths;
                    else if (workspaces.is_object() && workspaces.has("packages"))
                        workspaces["packages"] = paths;
                }
                if (lock.has("dependencies") && lock["dependencies"].is_object()) {
                    json::Document kept_deps = json::Document::make_object();
                    for (const auto& entry : lock["dependencies"].object) {
                        if (find_package("node_modules/" + entry.first) != nullptr)
                            kept_deps[entry.first] = entry.second;
                    }
                    lock["dependencies"] = kept_deps;
                }
                save_json_file(lockfile, lock);
            } else if (!lock_error.empty() && lock_error != "file does not exist") {
                warnings.push_back("package-lock.json could not be parsed for pruning; copied unchanged");
            }
        }
    }
    // Cargo workspace members.
    const fs::path cargo_toml = out / "Cargo.toml";
    if (fs::is_regular_file(cargo_toml, ec)) {
        const auto text = filesystem::read_file_checked(cargo_toml);
        if (text) {
            std::string value = *text;
            const std::size_t section = value.find("[workspace]");
            const std::size_t section_end = section == std::string::npos ? std::string::npos
                : value.find("\n[", section + 10);
            if (section != std::string::npos) {
                std::size_t members = value.find("members", section);
                if (members != std::string::npos && section_end != std::string::npos &&
                    members > section_end) members = std::string::npos;
                if (members != std::string::npos &&
                    value.compare(members, 7, "members") == 0) {
                    std::size_t after = members + 7;
                    while (after < value.size() &&
                           (value[after] == ' ' || value[after] == '\t' || value[after] == '='))
                        ++after;
                    if (after >= value.size() || value[after] != '[') members = std::string::npos;
                }
                const std::size_t open = members == std::string::npos ? std::string::npos
                                                                       : value.find('[', members);
                const std::size_t close = open == std::string::npos ? std::string::npos
                                                                    : value.find(']', open);
                if (close != std::string::npos && (section_end == std::string::npos || close < section_end)) {
                    std::string replacement = "members = [";
                    for (std::size_t i = 0; i < selected_paths.size(); ++i) {
                        if (i) replacement += ", ";
                        replacement += "\"" + selected_paths[i] + "\"";
                    }
                    replacement += "]";
                    value.replace(members, close - members + 1, replacement);
                    filesystem::write_file(cargo_toml.string(), value);
                }
            }
        }
    }
    // Python uv workspace members.
    const fs::path pyproject = out / "pyproject.toml";
    if (fs::is_regular_file(pyproject, ec)) {
        const auto text = filesystem::read_file_checked(pyproject);
        if (text) {
            std::string value = *text;
            const std::size_t section = value.find("[tool.uv.workspace]");
            const std::size_t section_end = section == std::string::npos ? std::string::npos
                : value.find("\n[", section + 19);
            if (section != std::string::npos) {
                std::size_t members = value.find("members", section);
                if (members != std::string::npos && section_end != std::string::npos &&
                    members > section_end) members = std::string::npos;
                if (members != std::string::npos &&
                    value.compare(members, 7, "members") == 0) {
                    std::size_t after = members + 7;
                    while (after < value.size() &&
                           (value[after] == ' ' || value[after] == '\t' || value[after] == '='))
                        ++after;
                    if (after >= value.size() || value[after] != '[') members = std::string::npos;
                }
                const std::size_t open = members == std::string::npos ? std::string::npos
                                                                       : value.find('[', members);
                const std::size_t close = open == std::string::npos ? std::string::npos
                                                                    : value.find(']', open);
                if (close != std::string::npos && (section_end == std::string::npos || close < section_end)) {
                    std::string replacement = "members = [";
                    for (std::size_t i = 0; i < selected_paths.size(); ++i) {
                        if (i) replacement += ", ";
                        replacement += "\"" + selected_paths[i] + "\"";
                    }
                    replacement += "]";
                    value.replace(members, close - members + 1, replacement);
                    filesystem::write_file(pyproject.string(), value);
                }
            }
        }
    }
    // pnpm workspace package list.
    const fs::path pnpm_workspace = out / "pnpm-workspace.yaml";
    if (fs::is_regular_file(pnpm_workspace, ec)) {
        const auto text = filesystem::read_file_checked(pnpm_workspace);
        if (text) {
            std::istringstream in(*text);
            std::string line;
            std::string rewritten;
            bool in_packages = false;
            bool wrote_packages = false;
            auto write_packages = [&]() {
                if (wrote_packages) return;
                rewritten += "packages:\n";
                for (const auto& path : selected_paths) rewritten += "  - " + path + "\n";
                wrote_packages = true;
            };
            while (std::getline(in, line)) {
                const std::string trimmed = lockfile_trim(line);
                const std::size_t indent = line.find_first_not_of(" \t");
                if (!in_packages && trimmed == "packages:") {
                    in_packages = true;
                    write_packages();
                    continue;
                }
                if (in_packages) {
                    if (!trimmed.empty() && trimmed.front() != '-' && indent == 0) {
                        in_packages = false;
                        rewritten += line + "\n";
                    }
                    continue;
                }
                rewritten += line + "\n";
            }
            if (!wrote_packages) rewritten += "packages:\n" + [&] {
                std::string block;
                for (const auto& path : selected_paths) block += "  - " + path + "\n";
                return block;
            }();
            filesystem::write_file(pnpm_workspace.string(), rewritten);
        }
    }
    // Go workspace use list.
    const fs::path go_work = out / "go.work";
    if (fs::is_regular_file(go_work, ec)) {
        const auto text = filesystem::read_file_checked(go_work);
        if (text) {
            std::string value = *text;
            std::string use_block = "use (\n";
            for (const auto& path : selected_paths)
                use_block += "\t./" + path + "\n";
            use_block += ")\n";
            const std::size_t use_pos = value.find("use (");
            if (use_pos != std::string::npos) {
                const std::size_t close = value.find(')', use_pos);
                if (close != std::string::npos) {
                    value.replace(use_pos, close - use_pos + 1, use_block.substr(0, use_block.size() - 1));
                } else {
                    value += use_block;
                }
            } else {
                const std::size_t line_pos = value.find("use ");
                if (line_pos != std::string::npos) {
                    const std::size_t line_end = value.find('\n', line_pos);
                    value.insert(line_end == std::string::npos ? value.size() : line_end + 1,
                                 use_block);
                } else {
                    value += "\n" + use_block;
                }
            }
            filesystem::write_file(go_work.string(), value);
        }
    }
}
} // namespace

int run_prune_command(int argc, char** argv) {
    const fs::path root = find_project_root(true);
    if (root.empty()) {
        console::error("not a Nift project (no .nift/config.json found)");
        return 1;
    }
    Config config;
    std::string error;
    if (!project_read::load_config(root, config, error) ||
        !expand_workspace_tasks(root, config, error)) {
        console::error(error);
        return 1;
    }
    if (!config.workspace.enabled) {
        console::error("prune requires a workspace project configuration");
        return 1;
    }
    std::vector<std::string> requested;
    std::string out_argument;
    bool force = false;
    bool json_output = false;
    for (int i = 2; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--json") { json_output = true; continue; }
        if (arg == "--force") { force = true; continue; }
        if (arg == "--out" || arg.rfind("--out=", 0) == 0) {
            if (arg == "--out") {
                if (i + 1 >= argc) { console::error("--out requires a path"); return 1; }
                out_argument = argv[++i];
            } else {
                out_argument = arg.substr(6);
            }
            continue;
        }
        if (!arg.empty() && arg[0] == '-') {
            console::error("unknown prune option '" + arg + "'");
            return 1;
        }
        requested.push_back(arg);
    }
    if (requested.empty()) {
        console::error("prune requires at least one project id");
        return 1;
    }
    if (out_argument.empty()) {
        console::error("prune requires --out PATH");
        return 1;
    }
    std::map<std::string, const WorkspaceProject*> by_id;
    for (const auto& project : config.workspace_projects) by_id[project.id] = &project;
    std::set<std::string> selected;
    std::deque<std::string> queue;
    for (const auto& id : requested) {
        if (!by_id.count(id)) {
            console::error("unknown project '" + id + "'");
            return 1;
        }
        if (selected.insert(id).second) queue.push_back(id);
    }
    while (!queue.empty()) {
        const std::string id = queue.front();
        queue.pop_front();
        for (const auto& dep : by_id.at(id)->dependency_ids) {
            if (!by_id.count(dep)) {
                console::error("project '" + id + "' depends on unknown project '" + dep + "'");
                return 1;
            }
            if (selected.insert(dep).second) queue.push_back(dep);
        }
    }
    fs::path out(out_argument);
    if (out.is_relative()) out = root / out;
    out = out.lexically_normal();
    std::error_code ec;
    if (fs::exists(out, ec)) {
        bool empty = true;
        if (fs::is_directory(out, ec)) {
            for (fs::directory_iterator it(out, ec), end; !ec && it != end; it.increment(ec)) {
                empty = false;
                break;
            }
        } else {
            empty = false;
        }
        if (!empty && !force) {
            console::error("prune output directory is not empty: " + out.generic_string() +
                           " (use --force to overwrite files)");
            return 1;
        }
    }
    fs::create_directories(out / ".nift", ec);
    if (ec) {
        console::error("cannot create prune output directory: " + ec.message());
        return 1;
    }
    std::uint64_t file_count = 0, byte_count = 0;
    for (const auto& id : selected) {
        const auto& project = *by_id.at(id);
        if (!copy_tree_filtered(root / project.path, out / project.path, out,
                                file_count, byte_count, error)) {
            console::error(error);
            return 1;
        }
    }
    // Copy root shared files referenced by ${WORKSPACE_ROOT}/ patterns.
    json::Document document;
    std::string parse_error;
    const fs::path config_path = root / ".nift" / "config.json";
    if (!load_json_file(config_path, document, parse_error) || !document.is_object()) {
        console::error("cannot read workspace config: " + parse_error);
        return 1;
    }
    std::vector<std::string> shared_patterns;
    collect_workspace_root_patterns(document, shared_patterns);
    std::set<std::string> copied;
    for (const auto& pattern : shared_patterns)
        copy_workspace_root_pattern(root, out, pattern, copied, file_count, byte_count);
    // Common root metadata/licence files.
    for (const char* name : {"package.json", "package-lock.json", "pnpm-workspace.yaml",
                             "pnpm-lock.yaml", "yarn.lock", "bun.lock", "bun.lockb",
                             "Cargo.toml", "Cargo.lock", "pyproject.toml", "uv.lock",
                             "go.work", "go.sum", "CMakeLists.txt", "pom.xml",
                             "build.sbt", "settings.gradle", "settings.gradle.kts",
                             "requirements.txt", "LICENSE", "LICENSE.md", "COPYING", "NOTICE"}) {
        const fs::path source = root / name;
        if (fs::is_regular_file(source, ec) && copied.insert(name).second) {
            std::string ignored_error;
            copy_tree_filtered(source, out / name, {}, file_count, byte_count, ignored_error);
        }
    }
    {
        std::vector<std::string> selected_paths;
        for (const auto& id : selected) selected_paths.push_back(by_id.at(id)->path);
        std::sort(selected_paths.begin(), selected_paths.end());
        std::vector<std::string> warnings;
        rewrite_pruned_root_manifests(root, out, selected_paths, warnings);
        for (const auto& warning : warnings)
            console::error("prune warning: " + warning);
    }
    // Rewrite workspace projects in the pruned config to the selected closure.
    fs::path workspace_document_path = document.has("config") ? fs::path("config") : fs::path("");
    json::Document* workspace_holder = nullptr;
    if (document.has("config") && document["config"].is_object() &&
        document["config"].has("workspace") && document["config"]["workspace"].is_object())
        workspace_holder = &document["config"]["workspace"];
    else if (document.has("workspace") && document["workspace"].is_object())
        workspace_holder = &document["workspace"];
    if (workspace_holder != nullptr) {
        json::Document projects = json::Document::make_array();
        for (const auto& id : selected) projects.push_back(by_id.at(id)->path);
        (*workspace_holder)["projects"] = projects;
    }
    if (!save_json_file(out / ".nift" / "config.json", document)) {
        console::error("cannot write pruned workspace config");
        return 1;
    }
    const fs::path tracked = root / ".nift" / "tracked.json";
    if (fs::is_regular_file(tracked, ec)) {
        std::string ignored_error;
        copy_tree_filtered(tracked, out / ".nift" / "tracked.json", {}, file_count, byte_count,
                           ignored_error);
    }
    if (json_output) {
        json::Document result = json::Document::make_object();
        result["schema_version"] = 2;
        result["out"] = out.generic_string();
        json::Document projects = json::Document::make_array();
        for (const auto& id : selected) projects.push_back(id);
        result["projects"] = projects;
        result["files"] = static_cast<double>(file_count);
        result["bytes"] = static_cast<double>(byte_count);
        std::cout << result.dump(2) << "\n";
    } else {
        std::cout << console::good("pruned") << " " << selected.size() << " project(s) to "
                  << out.generic_string() << " (" << file_count << " files, " << byte_count
                  << " bytes)\n";
    }
    return 0;
}

int run_external_manifest_command(int argc, char** argv) {
    std::string source;
    std::string out_path;
    bool json_output = false;
    std::vector<std::string> patterns;
    for (int i = 2; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--json") { json_output = true; continue; }
        if (arg == "--out" || arg.rfind("--out=", 0) == 0) {
            if (arg == "--out") {
                if (i + 1 >= argc) { console::error("--out requires a path"); return 1; }
                out_path = argv[++i];
            } else out_path = arg.substr(6);
            continue;
        }
        if (arg == "--input" || arg.rfind("--input=", 0) == 0) {
            if (arg == "--input") {
                if (i + 1 >= argc) { console::error("--input requires a pattern"); return 1; }
                patterns.push_back(argv[++i]);
            } else patterns.push_back(arg.substr(8));
            continue;
        }
        if (!arg.empty() && arg[0] == '-') {
            console::error("unknown external-manifest option '" + arg + "'");
            return 1;
        }
        if (!source.empty()) { console::error("external-manifest accepts one path"); return 1; }
        source = arg;
    }
    if (source.empty() || out_path.empty()) {
        console::error("usage: nift external-manifest PATH --out FILE [--input PATTERN]... [--json]");
        return 1;
    }
    fs::path root(source);
    std::error_code ec;
    root = fs::absolute(root, ec).lexically_normal();
    if (!fs::exists(root, ec)) {
        console::error("external path does not exist: " + root.generic_string());
        return 1;
    }
    TaskDefinition scan;
    if (patterns.empty()) scan.inputs = {"**"};
    else scan.inputs = patterns;
    std::map<std::string, InputEntry> entries;
    std::string error;
    if (fs::is_directory(root, ec)) {
        if (!collect_inputs(root, scan, entries, error, {}, nullptr)) {
            console::error(error);
            return 1;
        }
    } else {
        TaskDefinition file_task;
        file_task.inputs = {root.filename().generic_string()};
        if (!collect_inputs(root.parent_path(), file_task, entries, error, {}, nullptr)) {
            console::error(error);
            return 1;
        }
    }
    json::Document manifest = json::Document::make_object();
    manifest["schema"] = "nift-external-manifest-v1";
    json::Document array = json::Document::make_array();
    DigestWriter digest("nift-external-manifest-v1");
    for (const auto& item : entries) {
        json::Document entry = json::Document::make_object();
        entry["path"] = item.first;
        entry["type"] = item.second.type;
        entry["mode"] = static_cast<double>(item.second.mode);
        if (item.second.type == "file") {
            entry["size"] = static_cast<double>(item.second.size);
            entry["sha256"] = item.second.sha256;
        } else if (item.second.type == "symlink") {
            entry["link"] = item.second.link_target;
            if (!item.second.sha256.empty()) entry["sha256"] = item.second.sha256;
        }
        array.push_back(entry);
        digest.field("path", item.first);
        digest.field("type", item.second.type);
        digest.field_u64("mode", item.second.mode);
        if (item.second.type == "file") {
            digest.field_u64("size", item.second.size);
            digest.field("sha256", item.second.sha256);
        } else if (item.second.type == "symlink") {
            digest.field("link", item.second.link_target);
            if (!item.second.sha256.empty()) digest.field("sha256", item.second.sha256);
        }
    }
    const std::string manifest_digest = digest.hex();
    manifest["entries"] = array;
    manifest["digest"] = manifest_digest;
    const fs::path out(out_path);
    std::error_code out_ec;
    if (!out.parent_path().empty()) fs::create_directories(out.parent_path(), out_ec);
    if (!save_json_file(out, manifest)) {
        console::error("cannot write external manifest to " + out.generic_string());
        return 1;
    }
    if (json_output) {
        json::Document result = json::Document::make_object();
        result["schema_version"] = 2;
        result["out"] = out.lexically_normal().generic_string();
        result["entries"] = static_cast<double>(entries.size());
        result["digest"] = manifest_digest;
        std::cout << result.dump(2) << "\n";
    } else {
        std::cout << "wrote external manifest with " << entries.size() << " entries to "
                  << out.lexically_normal().generic_string() << "\n";
    }
    return 0;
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

bool handles_task_command(int argc, char** argv) {
    const std::string command = argc > 1 && argv && argv[1] ? argv[1] : "";
    if (command == "watch") {
        // Preserve the historical website `nift watch <directory> [ext] [template] [out]`
        // command while keeping `nift watch [options] <task>...` as the task watcher.
        bool task_option = false;
        for (int i = 2; i < argc; ++i) {
            const std::string arg = argv[i] ? argv[i] : "";
            if (!arg.empty() && arg[0] == '-') { task_option = true; break; }
        }
        if (!task_option) {
            if (argc >= 4) {
                const std::string second = argv[3] ? argv[3] : "";
                if (!second.empty() && second[0] == '.') return false; // legacy extension argument
                if (argc >= 5) return false; // legacy template/output arguments
            }
            // Prefer a declared task of the same name over an existing directory.
            std::string config_error;
            Config config;
            bool config_loaded = false;
            const fs::path root = find_task_root(config, config_loaded, config_error);
            if (!root.empty() && !config.tasks.empty()) {
                if (argc > 2 && argv[2] && config.tasks.count(argv[2])) return true;
            }
            if (argc == 3 && argv[2]) {
                const std::string arg = argv[2];
                std::error_code ec;
                if (arg.find('/') != std::string::npos || arg.find('\\') != std::string::npos ||
                    (!arg.empty() && arg.back() == '/') || fs::is_directory(fs::path(arg), ec))
                    return false;
            }
        }
    }
    return command == "tasks" || command == "cache" || command == "watch" ||
           command == "projects" || command == "graph" || command == "explain" ||
           command == "prune" || command == "worker" || command == "external-manifest";
}

int run_task_command(int argc, char** argv, const char* self_executable) {
    if (argc > 1 && std::string(argv[1]) == "tasks")
        return run_tasks_command(argc, argv, self_executable);
    if (argc > 1 && std::string(argv[1]) == "cache")
        return run_cache_command(argc, argv);
    if (argc > 1 && std::string(argv[1]) == "watch")
        return run_watch_command(argc, argv, self_executable);
    if (argc > 1 && std::string(argv[1]) == "projects")
        return run_projects_command(argc, argv);
    if (argc > 1 && std::string(argv[1]) == "graph")
        return run_graph_command(argc, argv);
    if (argc > 1 && std::string(argv[1]) == "explain")
        return run_explain_command(argc, argv, self_executable);
    if (argc > 1 && std::string(argv[1]) == "prune")
        return run_prune_command(argc, argv);
    if (argc > 1 && std::string(argv[1]) == "worker")
        return run_worker_command(argc, argv);
    if (argc > 1 && std::string(argv[1]) == "external-manifest")
        return run_external_manifest_command(argc, argv);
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
    row("watch", "[options] <task>...", "Rerun dependent tasks when watched inputs change");
    row("projects", "[--json] [--affected]", "List workspace projects, tags, dependencies and tasks");
    row("graph", "[--json] [tasks...]", "Inspect expanded task graph with dependants and services");
    row("explain", "<task> [options]", "Explain task configuration and cache decisions");
    row("prune", "<project>... --out PATH", "Copy a dependency-closed workspace subset for deployment");
    row("worker", "--coordinator URL --workdir PATH", "Run a self-hosted distributed execution worker");
    row("external-manifest", "PATH --out FILE", "Generate a validated reusable external input fingerprint manifest");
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
