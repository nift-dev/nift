#include "Json.h"
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC optimize("Os")
#endif
#include "TaskCache.h"
#include "FileSystem.h"
#include "JsonFile.h"
#include "Json.h"
#include "Sha256.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <limits>
#include <cstring>
#include <fstream>
#include <set>
#include <sstream>
#include <string_view>
#include <unordered_set>
#include <thread>
#ifndef _WIN32
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#ifdef __linux__
#include <sys/ioctl.h>
#include <linux/fs.h>
#endif
#else
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace fs = std::filesystem;

namespace nift::tasks {

namespace {

constexpr std::size_t kIoBufferSize = 64 * 1024;

std::atomic<unsigned long long> temp_counter{0};

std::string sha256_text(const std::string& text) {
    const auto digest = nift::crypto::sha256_bytes(text.data(), text.size());
    return nift::crypto::sha256_hex(digest);
}

bool valid_sha256_hex(const std::string& value) {
    if (value.size() != 64) return false;
    for (char c : value) {
        const bool digit = c >= '0' && c <= '9';
        const bool lower = c >= 'a' && c <= 'f';
        if (!digit && !lower) return false;
    }
    return true;
}

bool write_atomic(const fs::path& path, const std::string& bytes, std::string& error) {
    if (!filesystem::write_file(path, bytes)) {
        error = "cannot write " + path.generic_string();
        return false;
    }
    return true;
}

fs::path temp_path_in(const fs::path& dir, const char* prefix) {
    std::error_code ec;
    fs::create_directories(dir, ec);
    const auto pid =
#ifdef _WIN32
        static_cast<unsigned long long>(GetCurrentProcessId());
#else
        static_cast<unsigned long long>(getpid());
#endif
    const auto id = temp_counter.fetch_add(1, std::memory_order_relaxed);
    return dir / (std::string(prefix) + "-" + std::to_string(pid) + "-" + std::to_string(id));
}

std::string trim_reference_line(std::string value) {
    while (!value.empty() && (value.back() == '\n' || value.back() == '\r' ||
                              value.back() == ' ' || value.back() == '\t'))
        value.pop_back();
    std::size_t start = 0;
    while (start < value.size() && (value[start] == ' ' || value[start] == '\t')) ++start;
    return value.substr(start);
}

bool read_first_line(const fs::path& path, std::string& line) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return false;
    if (!std::getline(in, line)) return false;
    line = trim_reference_line(std::move(line));
    return !line.empty();
}

fs::path canonical_best_effort(const fs::path& path) {
    std::error_code ec;
    fs::path result = fs::weakly_canonical(path, ec);
    if (ec) result = fs::absolute(path, ec);
    if (ec) result = path;
    return result.lexically_normal();
}

bool looks_like_git_dir(const fs::path& path) {
    std::error_code ec;
    return fs::is_directory(path, ec) &&
           (fs::exists(path / "HEAD", ec) || fs::exists(path / "objects", ec));
}

fs::path find_git_common_dir(const fs::path& root) {
    std::error_code ec;
    fs::path current = canonical_best_effort(root);
    while (!current.empty()) {
        const fs::path dot_git = current / ".git";
        if (fs::is_directory(dot_git, ec)) {
            const fs::path candidate = canonical_best_effort(dot_git);
            if (looks_like_git_dir(candidate)) return candidate;
        } else if (fs::is_regular_file(dot_git, ec)) {
            std::string line;
            if (read_first_line(dot_git, line) && line.rfind("gitdir: ", 0) == 0) {
                fs::path git_dir(line.substr(8));
                if (git_dir.is_relative()) git_dir = current / git_dir;
                git_dir = canonical_best_effort(git_dir);
                if (looks_like_git_dir(git_dir)) {
                    std::string commons;
                    if (read_first_line(git_dir / "commondir", commons)) {
                        fs::path common_path(commons);
                        if (common_path.is_relative()) common_path = git_dir / common_path;
                        common_path = canonical_best_effort(common_path);
                        if (looks_like_git_dir(common_path)) return common_path;
                    }
                    return git_dir;
                }
            }
        }
        const fs::path parent = current.parent_path();
        if (parent == current) break;
        current = parent;
    }
    return {};
}

std::string derive_default_namespace(const fs::path& root) {
    const fs::path git_common = find_git_common_dir(root);
    if (!git_common.empty())
        return "repo-" + sha256_text(git_common.generic_string()).substr(0, 16);
    return "dir-" + sha256_text(canonical_best_effort(root).generic_string()).substr(0, 16);
}

json::Document output_to_json(const OutputEntry& entry, bool include_mtime) {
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

bool integer_in_range(const json::Document& value, double low, double high) {
    if (!value.is_number()) return false;
    const double number = value.num;
    return std::isfinite(number) && std::floor(number) == number &&
           number >= low && number <= high;
}

bool output_from_json(const json::Document& d, OutputEntry& entry) {
    if (!d.is_object() || !d.has("path") || !d.has("type") ||
        !d["path"].is_string() || !d["type"].is_string()) return false;
    entry = OutputEntry{};
    entry.path = d["path"].string;
    entry.type = d["type"].string;
    if (entry.type == "file") {
        const double max_u64 = static_cast<double>(std::numeric_limits<std::uint64_t>::max());
        if (!d.has("size") || !integer_in_range(d["size"], 0.0, max_u64) ||
            !d.has("sha256") || !d["sha256"].is_string()) return false;
        entry.size = static_cast<std::uint64_t>(d["size"].num);
        entry.sha256 = d["sha256"].string;
        if (!valid_sha256_hex(entry.sha256)) return false;
        if (!d.has("mode") || !integer_in_range(d["mode"], 0.0, 0777.0)) return false;
        entry.mode = static_cast<unsigned>(d["mode"].num);
    } else if (entry.type == "symlink") {
        if (!d.has("link") || !d["link"].is_string()) return false;
        entry.link_target = d["link"].string;
        if (entry.link_target.empty() || entry.link_target.find('\0') != std::string::npos) return false;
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

} // namespace

struct FileLock::Impl {
#ifdef _WIN32
    HANDLE handle = INVALID_HANDLE_VALUE;
#else
    int fd = -1;
#endif
    bool locked = false;
};

FileLock::FileLock() : impl_(new Impl()) {}
FileLock::~FileLock() { unlock(); }
FileLock::FileLock(FileLock&& other) noexcept : impl_(std::move(other.impl_)) {
    if (!impl_) impl_.reset(new Impl());
}
FileLock& FileLock::operator=(FileLock&& other) noexcept {
    if (this != &other) {
        unlock();
        impl_ = std::move(other.impl_);
        if (!impl_) impl_.reset(new Impl());
    }
    return *this;
}

bool FileLock::held() const { return impl_ && impl_->locked; }

bool FileLock::try_lock(const fs::path& path, LockMode mode, std::string& error) {
    unlock();
    error.clear();
    std::error_code ec;
    fs::create_directories(path.parent_path(), ec);
#ifndef _WIN32
    const int fd = ::open(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0666);
    if (fd < 0) {
        error = "cannot open lock file " + path.generic_string() + ": " + std::strerror(errno);
        return false;
    }
    const int operation = (mode == LockMode::Exclusive ? LOCK_EX : LOCK_SH) | LOCK_NB;
    if (::flock(fd, operation) != 0) {
        const int saved = errno;
        ::close(fd);
        if (saved == EWOULDBLOCK || saved == EAGAIN) return false;
        error = "cannot lock " + path.generic_string() + ": " + std::strerror(saved);
        return false;
    }
    impl_->fd = fd;
    impl_->locked = true;
    return true;
#else
    std::wstring wide = path.wstring();
    HANDLE handle = ::CreateFileW(wide.c_str(), GENERIC_READ | GENERIC_WRITE,
                                  FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                  nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle == INVALID_HANDLE_VALUE) {
        error = "cannot open lock file " + path.generic_string();
        return false;
    }
    OVERLAPPED overlapped{};
    DWORD flags = LOCKFILE_FAIL_IMMEDIATELY;
    if (mode == LockMode::Exclusive) flags |= LOCKFILE_EXCLUSIVE_LOCK;
    if (!::LockFileEx(handle, flags, 0, 1, 0, &overlapped)) {
        const DWORD code = ::GetLastError();
        ::CloseHandle(handle);
        if (code == ERROR_LOCK_VIOLATION || code == ERROR_IO_PENDING) return false;
        error = "cannot lock " + path.generic_string();
        return false;
    }
    impl_->handle = handle;
    impl_->locked = true;
    return true;
#endif
}

bool FileLock::lock(const fs::path& path, LockMode mode,
                    const std::function<bool()>& cancelled, std::string& error) {
    for (;;) {
        if (cancelled && cancelled()) {
            error = "cancelled";
            return false;
        }
        if (try_lock(path, mode, error)) return true;
        if (!error.empty()) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
}

void FileLock::unlock() {
    if (!impl_ || !impl_->locked) return;
#ifndef _WIN32
    if (impl_->fd >= 0) {
        ::flock(impl_->fd, LOCK_UN);
        ::close(impl_->fd);
        impl_->fd = -1;
    }
#else
    if (impl_->handle != INVALID_HANDLE_VALUE) {
        OVERLAPPED overlapped{};
        ::UnlockFileEx(impl_->handle, 0, 1, 0, &overlapped);
        ::CloseHandle(impl_->handle);
        impl_->handle = INVALID_HANDLE_VALUE;
    }
#endif
    impl_->locked = false;
}

std::string task_namespace_for(const fs::path& root, const std::string& configured) {
    if (configured.empty()) return derive_default_namespace(root);
    return "ns-" + sha256_text(configured).substr(0, 16);
}

std::string task_cache_worktree_shared_directory(const fs::path& root) {
    const fs::path git_common = find_git_common_dir(root);
    if (git_common.empty()) return {};
    return (git_common / "nift-task-cache").lexically_normal().generic_string();
}

std::string task_cache_source_directory(const fs::path& root, const std::string& configured) {
    if (configured.empty()) return (root / ".nift" / "task-cache").lexically_normal().generic_string();
    const fs::path configured_path(configured);
    const fs::path resolved = configured_path.is_absolute() ? configured_path : root / configured_path;
    return resolved.lexically_normal().generic_string();
}

TaskCache::TaskCache(fs::path root, bool explicitly_shared, std::string namespace_id,
                     long long max_bytes)
    : root_(std::move(root)), explicitly_shared_(explicitly_shared),
      namespace_id_(std::move(namespace_id)), max_bytes_(max_bytes) {}

fs::path TaskCache::namespace_root() const { return root_ / "v1" / namespace_id_; }
fs::path TaskCache::entries_dir() const { return namespace_root() / "entries"; }
fs::path TaskCache::objects_dir() const { return root_ / "v1" / "objects"; }
fs::path TaskCache::locks_dir() const { return root_ / "v1" / "locks"; }
fs::path TaskCache::failures_dir() const { return namespace_root() / "failures"; }
fs::path TaskCache::tmp_dir() const { return root_ / "v1" / "tmp"; }
fs::path TaskCache::maintenance_lock_path() const { return root_ / "v1" / "maintenance.lock"; }
fs::path TaskCache::entry_path(const std::string& key) const {
    return entries_dir() / key.substr(0, 2) / (key + ".json");
}
fs::path TaskCache::entry_access_path(const std::string& key) const {
    return entries_dir() / key.substr(0, 2) / (key + ".access");
}
fs::path TaskCache::object_path(const std::string& sha) const {
    return objects_dir() / sha.substr(0, 2) / sha;
}
fs::path TaskCache::key_lock_path(const std::string& key) const {
    return locks_dir() / namespace_id_ / (key + ".lock");
}
fs::path TaskCache::failure_path(const std::string& key) const {
    return failures_dir() / key.substr(0, 2) / (key + ".json");
}

bool TaskCache::ensure_layout(std::string& error) const {
    std::error_code ec;
    fs::create_directories(entries_dir(), ec);
    if (ec) { error = "cannot create task cache entries directory: " + ec.message(); return false; }
    fs::create_directories(objects_dir(), ec);
    if (ec) { error = "cannot create task cache objects directory: " + ec.message(); return false; }
    fs::create_directories(locks_dir() / namespace_id_, ec);
    if (ec) { error = "cannot create task cache locks directory: " + ec.message(); return false; }
    fs::create_directories(failures_dir(), ec);
    if (ec) { error = "cannot create task cache failures directory: " + ec.message(); return false; }
    fs::create_directories(tmp_dir(), ec);
    if (ec) { error = "cannot create task cache temporary directory: " + ec.message(); return false; }
    return true;
}

namespace {
bool parse_manifest_document(const json::Document& d, const std::string& key,
                             CacheManifest& manifest, std::string& error) {
    if (!valid_sha256_hex(key)) { error = "invalid cache key"; return false; }
    if (!d.is_object()) { error = "cache manifest is not an object"; return false; }
    if (!d.has("schema") || !integer_in_range(d["schema"], kTaskCacheSchemaVersion,
                                              kTaskCacheSchemaVersion)) {
        error = "unsupported cache manifest schema";
        return false;
    }
    if (!d.has("key") || !d["key"].is_string() || d["key"].string != key) {
        error = "cache manifest key mismatch";
        return false;
    }
    if (!d.has("task") || !d["task"].is_string() || d["task"].string.empty()) {
        error = "cache manifest task missing";
        return false;
    }
    manifest = CacheManifest{};
    manifest.schema = kTaskCacheSchemaVersion;
    manifest.key = key;
    manifest.task = d["task"].string;
    if (!d.has("platform") || !d["platform"].is_string() || d["platform"].string.empty()) {
        error = "cache manifest platform missing";
        return false;
    }
    manifest.platform = d["platform"].string;
    if (!d.has("commandSha") || !d["commandSha"].is_string() ||
        !valid_sha256_hex(d["commandSha"].string)) {
        error = "cache manifest command digest missing or invalid";
        return false;
    }
    manifest.command_sha = d["commandSha"].string;
    if (!d.has("configSha") || !d["configSha"].is_string() ||
        !valid_sha256_hex(d["configSha"].string)) {
        error = "cache manifest configuration digest missing or invalid";
        return false;
    }
    manifest.config_sha = d["configSha"].string;
    const double max_ll = static_cast<double>(std::numeric_limits<long long>::max());
    if (!d.has("durationMs") || !integer_in_range(d["durationMs"], 0.0, max_ll)) {
        error = "cache manifest duration missing or invalid";
        return false;
    }
    manifest.original_duration_ms = static_cast<long long>(d["durationMs"].num);
    if (!d.has("exitCode") || !integer_in_range(d["exitCode"], 0.0, 2147483647.0)) {
        error = "cache manifest exit code missing or invalid";
        return false;
    }
    manifest.exit_code = static_cast<int>(d["exitCode"].num);
    if (manifest.exit_code != 0) { error = "cache manifest is not a successful result"; return false; }
    if (!d.has("outputless") || !d["outputless"].is_bool()) {
        error = "cache manifest outputless flag missing or invalid";
        return false;
    }
    manifest.outputless = d["outputless"].boolean;
    if (d.has("stdout")) {
        if (!d["stdout"].is_string()) { error = "cache manifest stdout invalid"; return false; }
        manifest.stdout_log = d["stdout"].string;
    }
    if (d.has("stderr")) {
        if (!d["stderr"].is_string()) { error = "cache manifest stderr invalid"; return false; }
        manifest.stderr_log = d["stderr"].string;
    }
    if (d.has("stdoutTruncated")) {
        if (!d["stdoutTruncated"].is_bool()) { error = "cache manifest stdoutTruncated invalid"; return false; }
        manifest.stdout_truncated = d["stdoutTruncated"].boolean;
    }
    if (d.has("stderrTruncated")) {
        if (!d["stderrTruncated"].is_bool()) { error = "cache manifest stderrTruncated invalid"; return false; }
        manifest.stderr_truncated = d["stderrTruncated"].boolean;
    }
    if (d.has("created")) {
        if (!d["created"].is_string()) { error = "cache manifest created invalid"; return false; }
        manifest.created_unix = d["created"].string;
    }
    if (!d.has("outputs") || !d["outputs"].is_array()) {
        error = "cache manifest outputs missing";
        return false;
    }
    std::unordered_set<std::string_view> seen;
    seen.reserve(d["outputs"].array.size());
    manifest.outputs.reserve(d["outputs"].array.size());
    for (const auto& item : d["outputs"].array) {
        OutputEntry entry;
        if (!output_from_json(item, entry)) { error = "invalid output entry in cache manifest"; return false; }
        std::string normalized_path;
        if (entry.path.empty() || entry.path.find('*') != std::string::npos ||
            entry.path.find('?') != std::string::npos ||
            !normalize_relative_pattern(entry.path, normalized_path) ||
            normalized_path != entry.path || is_private_task_path(entry.path) ||
            entry.path.find(".nift-task-restore-") != std::string::npos) {
            error = "unsafe output path in cache manifest";
            return false;
        }
        if (entry.type == "symlink" && entry.link_target.find('\0') != std::string::npos) {
            error = "invalid symlink target in cache manifest";
            return false;
        }
        manifest.outputs.push_back(std::move(entry));
        if (!seen.insert(std::string_view(manifest.outputs.back().path)).second) {
            error = "duplicate output path in cache manifest";
            return false;
        }
    }
    if (d.has("signatureAlg")) {
        if (!d["signatureAlg"].is_string()) { error = "cache manifest signatureAlg invalid"; return false; }
        manifest.signature_alg = d["signatureAlg"].string;
    }
    if (d.has("signature")) {
        if (!d["signature"].is_string()) { error = "cache manifest signature invalid"; return false; }
        manifest.signature = d["signature"].string;
    }
    if (manifest.outputless != manifest.outputs.empty()) {
        error = "cache manifest outputless flag is inconsistent";
        return false;
    }
    return true;
}

bool load_manifest_at(const fs::path& path, const std::string& key,
                      CacheManifest& manifest, std::string& error) {
    if (!valid_sha256_hex(key)) { error = "invalid cache key"; return false; }
    json::Document d;
    if (!load_json_file(path, d, error)) return false;
    return parse_manifest_document(d, key, manifest, error);
}

json::Document manifest_to_document(const CacheManifest& manifest) {
    json::Document d = json::Document::make_object();
    d["schema"] = kTaskCacheSchemaVersion;
    d["key"] = manifest.key;
    d["task"] = manifest.task;
    d["platform"] = manifest.platform;
    d["commandSha"] = manifest.command_sha;
    d["configSha"] = manifest.config_sha;
    d["durationMs"] = static_cast<double>(manifest.original_duration_ms);
    d["exitCode"] = manifest.exit_code;
    d["outputless"] = manifest.outputless;
    d["stdout"] = manifest.stdout_log;
    d["stderr"] = manifest.stderr_log;
    d["stdoutTruncated"] = manifest.stdout_truncated;
    d["stderrTruncated"] = manifest.stderr_truncated;
    d["created"] = manifest.created_unix;
    if (!manifest.signature_alg.empty()) d["signatureAlg"] = manifest.signature_alg;
    if (!manifest.signature.empty()) d["signature"] = manifest.signature;
    json::Document outputs = json::Document::make_array();
    for (const auto& entry : manifest.outputs)
        outputs.push_back(output_to_json(entry, false));
    d["outputs"] = outputs;
    return d;
}
} // namespace

bool TaskCache::load_manifest(const std::string& key, CacheManifest& manifest,
                              std::string& error) const {
    return load_manifest_at(entry_path(key), key, manifest, error);
}

namespace {
fs::path dirty_marker_path(const fs::path& root, const std::string& namespace_id) {
    return root / "v1" / ("cache-dirty-" + namespace_id);
}
fs::path auto_prune_state_path(const fs::path& root, const std::string& namespace_id) {
    return root / "v1" / ("auto-prune-state-" + namespace_id);
}
bool mark_cache_dirty(const fs::path& root, const std::string& namespace_id,
                      std::string& error) {
    error.clear();
    if (namespace_id.empty()) {
        error = "cannot record task cache dirty state for an empty namespace";
        return false;
    }
    std::error_code ec;
    fs::create_directories(root / "v1", ec);
    if (ec) {
        error = "cannot create task cache maintenance directory: " + ec.message();
        return false;
    }
    const fs::path marker = dirty_marker_path(root, namespace_id);
    std::ofstream out(marker, std::ios::binary | std::ios::trunc);
    if (!out) {
        // A state file left behind without a trustworthy dirty marker must not
        // suppress the next authoritative maintenance scan.
        std::error_code remove_ec;
        fs::remove(auto_prune_state_path(root, namespace_id), remove_ec);
        error = "cannot create task cache dirty marker: " + marker.generic_string();
        return false;
    }
    out << "1\n";
    out.flush();
    if (!out.good()) {
        out.close();
        std::error_code remove_ec;
        fs::remove(auto_prune_state_path(root, namespace_id), remove_ec);
        error = "cannot write task cache dirty marker: " + marker.generic_string();
        return false;
    }
    out.close();
    if (!out) {
        std::error_code remove_ec;
        fs::remove(auto_prune_state_path(root, namespace_id), remove_ec);
        error = "cannot finalize task cache dirty marker: " + marker.generic_string();
        return false;
    }
    return true;
}
void clear_namespace_maintenance_state(const fs::path& root, const std::string& namespace_id) {
    if (namespace_id.empty()) return;
    std::error_code ec;
    fs::remove(dirty_marker_path(root, namespace_id), ec);
    ec.clear();
    fs::remove(auto_prune_state_path(root, namespace_id), ec);
}
bool clear_all_maintenance_state(const fs::path& root) {
    std::error_code ec;
    const fs::path v1 = root / "v1";
    if (!fs::exists(v1, ec)) return !ec;
    if (ec) return false;
    std::vector<fs::path> remove_paths;
    for (fs::directory_iterator it(v1, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code type_ec;
        if (!it->is_regular_file(type_ec) && !it->is_symlink(type_ec)) continue;
        const std::string name = it->path().filename().string();
        if (name == "cache-dirty" || name == "auto-prune-state" ||
            name == "auto-prune-state.tmp" ||
            name.rfind("cache-dirty-", 0) == 0 ||
            name.rfind("auto-prune-state-", 0) == 0) {
            remove_paths.push_back(it->path());
        }
    }
    bool ok = !ec;
    for (const auto& path : remove_paths) {
        std::error_code remove_ec;
        fs::remove(path, remove_ec);
        if (remove_ec) ok = false;
    }
    // If a maintenance-state file could not be removed, leave an explicit
    // legacy global dirty marker so every namespace falls back to an
    // authoritative scan instead of trusting potentially stale per-namespace
    // state.
    if (!ok) {
        std::ofstream marker(v1 / "cache-dirty", std::ios::binary | std::ios::trunc);
        if (marker) {
            marker << "1\n";
            marker.flush();
        }
        return false;
    }
    return true;
}
bool directory_write_stamp(const fs::path& path, std::string& stamp) {
    std::error_code ec;
    const auto status = fs::symlink_status(path, ec);
    if (ec) return false;
    if (!fs::exists(status)) { stamp = "-"; return true; }
    if (!fs::is_directory(status)) { stamp = "x"; return true; }
    const auto mtime = fs::last_write_time(path, ec);
    if (ec) return false;
    stamp = std::to_string(std::chrono::duration_cast<std::chrono::nanoseconds>(
        mtime.time_since_epoch()).count());
    return true;
}
bool maintenance_fingerprint(const fs::path& root, const std::string& namespace_id,
                             std::string& out) {
    out.clear();
    if (namespace_id.empty()) return false;
    std::error_code ec;
    const fs::path entries = root / "v1" / namespace_id / "entries";
    const fs::path objects = root / "v1" / "objects";
    std::string data = "nift-cache-layout-v1\n";
    auto add_stamp = [&](const fs::path& path, const std::string& label) -> bool {
        std::string stamp;
        if (!directory_write_stamp(path, stamp)) return false;
        data += label;
        data += "\t";
        data += stamp;
        data += "\n";
        return true;
    };
    if (!add_stamp(entries, "entries")) return false;
    if (!add_stamp(objects, "objects")) return false;
    auto add_prefixes = [&](const fs::path& base, const std::string& label) -> bool {
        std::error_code dir_ec;
        const auto status = fs::symlink_status(base, dir_ec);
        if (dir_ec) return false;
        if (!fs::exists(status) || !fs::is_directory(status)) return true;
        std::map<std::string, std::string> stamps;
        for (fs::directory_iterator it(base, dir_ec), end; !dir_ec && it != end; it.increment(dir_ec)) {
            std::error_code type_ec;
            if (!it->is_directory(type_ec)) continue;
            if (type_ec) return false;
            std::string stamp;
            if (!directory_write_stamp(it->path(), stamp)) return false;
            stamps[it->path().filename().string()] = stamp;
        }
        if (dir_ec) return false;
        for (const auto& item : stamps) {
            data += label;
            data += ":";
            data += item.first;
            data += "\t";
            data += item.second;
            data += "\n";
        }
        return true;
    };
    if (!add_prefixes(entries, "entries-prefix")) return false;
    if (!add_prefixes(objects, "objects-prefix")) return false;
    out = sha256_text(data);
    return true;
}
bool read_auto_prune_state(const fs::path& root, const std::string& namespace_id,
                           long long& limit, std::string& fingerprint) {
    if (namespace_id.empty()) return false;
    std::ifstream in(auto_prune_state_path(root, namespace_id));
    if (!in) return false;
    std::string key;
    std::string value;
    long long parsed_limit = 0;
    int parsed_schema = 0;
    int parsed_all = 1;
    std::string parsed_namespace;
    std::string parsed_fingerprint;
    bool have_limit = false;
    while (in >> key) {
        if (!(in >> value)) return false;
        if (key == "schema") {
            try { parsed_schema = std::stoi(value); } catch (...) { return false; }
        } else if (key == "namespace") {
            parsed_namespace = value;
        } else if (key == "limit") {
            try { parsed_limit = std::stoll(value); } catch (...) { return false; }
            have_limit = true;
        } else if (key == "all") {
            try { parsed_all = std::stoi(value); } catch (...) { return false; }
        } else if (key == "fingerprint") {
            parsed_fingerprint = value;
        } else {
            return false;
        }
    }
    if (!have_limit || parsed_schema != 3 || parsed_all != 0 ||
        parsed_namespace != namespace_id || !valid_sha256_hex(parsed_fingerprint))
        return false;
    limit = parsed_limit;
    fingerprint = parsed_fingerprint;
    return true;
}
bool write_auto_prune_state(const fs::path& root, const std::string& namespace_id,
                            long long limit, bool all_namespaces) {
    if (all_namespaces) {
        return clear_all_maintenance_state(root);
    }
    if (namespace_id.empty()) return false;
    std::error_code ec;
    fs::create_directories(root / "v1", ec);
    if (ec) return false;
    std::string fingerprint;
    if (!maintenance_fingerprint(root, namespace_id, fingerprint)) return false;
    const fs::path temp = root / "v1" / ("auto-prune-state-" + namespace_id + ".tmp");
    {
        std::ofstream out(temp, std::ios::binary | std::ios::trunc);
        if (!out) return false;
        out << "schema 3\nnamespace " << namespace_id << "\nlimit " << limit
            << "\nall 0\nfingerprint " << fingerprint << "\n";
        out.flush();
        if (!out.good()) { out.close(); fs::remove(temp, ec); return false; }
        out.close();
        if (!out) { fs::remove(temp, ec); return false; }
    }
    const fs::path target = auto_prune_state_path(root, namespace_id);
    fs::rename(temp, target, ec);
    if (ec) {
        // Windows cannot rename over an existing file; remove the old state so
        // interruption yields an untrusted/missing state that forces a rescan.
        std::error_code remove_ec;
        fs::remove(target, remove_ec);
        ec.clear();
        fs::rename(temp, target, ec);
    }
    if (ec) {
        fs::remove(temp, ec);
        return false;
    }
    fs::remove(dirty_marker_path(root, namespace_id), ec);
    return true;
}
}

bool TaskCache::write_manifest(const CacheManifest& manifest, std::string& error) const {
    if (!valid_sha256_hex(manifest.key)) { error = "invalid cache key"; return false; }
    if (!ensure_layout(error)) return false;
    // Mark before publication so a crash between visibility and clearing cannot
    // make a dirty cache look clean to automatic maintenance. Fail closed if the
    // marker cannot be recorded.
    std::string dirty_error;
    if (!mark_cache_dirty(root_, namespace_id_, dirty_error)) {
        error = dirty_error;
        return false;
    }
    if (!save_json_file(entry_path(manifest.key), manifest_to_document(manifest))) {
        error = "cannot write task cache manifest";
        return false;
    }
    return true;
}

bool TaskCache::parse_manifest_text(const std::string& text, const std::string& key,
                                    CacheManifest& manifest, std::string& error) {
    json::Document d;
    if (!nift_json::parse(text, d, error)) {
        if (error.empty()) error = "invalid cache manifest JSON";
        return false;
    }
    return parse_manifest_document(d, key, manifest, error);
}

std::string TaskCache::serialize_manifest(const CacheManifest& manifest) {
    return manifest_to_document(manifest).dump(2) + "\n";
}

bool TaskCache::remove_entry(const std::string& key, std::string& error) const {
    std::error_code ec;
    const fs::path manifest = entry_path(key);
    fs::remove(manifest, ec);
    if (ec) { error = "cannot remove cache manifest: " + ec.message(); return false; }
    ec.clear();
    fs::remove(entry_access_path(key), ec);
    ec.clear();
    const fs::path access = entry_access_path(key);
    fs::remove(access, ec);
    return true;
}

bool TaskCache::touch_entry(const std::string& key, long long unix_seconds,
                            std::string& error) const {
    const fs::path path = entry_access_path(key);
    std::error_code ec;
    fs::create_directories(path.parent_path(), ec);
    if (ec) { error = ec.message(); return false; }
    return write_atomic(path, std::to_string(unix_seconds) + "\n", error);
}

long long TaskCache::entry_access_time(const std::string& key) const {
    const fs::path access = entry_access_path(key);
    const auto text = filesystem::read_file_checked(access);
    if (text) {
        try { return std::stoll(*text); } catch (...) {}
    }
    return 0;
}

bool TaskCache::store_object_from_file(const fs::path& source,
                                       std::string& sha256, std::uint64_t& size,
                                       std::string& error) const {
    if (!ensure_layout(error)) return false;
    if (!mark_cache_dirty(root_, namespace_id_, error)) return false;
    std::ifstream in(source, std::ios::binary);
    if (!in) {
        error = "cannot read artifact " + source.generic_string();
        return false;
    }
    const fs::path temp = temp_path_in(tmp_dir(), "obj");
    std::ofstream out(temp, std::ios::binary | std::ios::trunc);
    if (!out) {
        error = "cannot write cache temporary object";
        return false;
    }
    nift::crypto::Sha256 hasher;
    std::vector<char> buffer(kIoBufferSize);
    std::uint64_t total = 0;
    while (in) {
        in.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
        const auto got = in.gcount();
        if (got > 0) {
            hasher.update(buffer.data(), static_cast<std::size_t>(got));
            out.write(buffer.data(), got);
            if (!out) {
                out.close();
                std::error_code ignored;
                fs::remove(temp, ignored);
                error = "cannot write cache object";
                return false;
            }
            total += static_cast<std::uint64_t>(got);
        }
    }
    if (!in.eof()) {
        out.close();
        std::error_code ignored;
        fs::remove(temp, ignored);
        error = "I/O error reading artifact " + source.generic_string();
        return false;
    }
    out.close();
    if (!out) {
        std::error_code ignored;
        fs::remove(temp, ignored);
        error = "cannot finalize cache object";
        return false;
    }
    const auto digest = hasher.finish();
    sha256 = nift::crypto::sha256_hex(digest);
    size = total;
    const fs::path destination = object_path(sha256);
    std::error_code ec;
    fs::create_directories(destination.parent_path(), ec);
    if (ec) {
        std::error_code ignored;
        fs::remove(temp, ignored);
        error = "cannot create cache object directory: " + ec.message();
        return false;
    }
    if (fs::exists(destination, ec)) {
        std::string verify_error;
        if (verify_object(sha256, size, nullptr, verify_error)) {
            std::error_code ignored;
            fs::remove(temp, ignored);
            return true;
        }
        // Replace a corrupted existing object with the verified new copy.
        std::error_code remove_ec;
        fs::remove(destination, remove_ec);
        ec.clear();
    }
    fs::rename(temp, destination, ec);
    if (ec) {
        // A concurrent publisher may have created the same content-addressed
        // object first. That result is equivalent, so keep the existing file.
        std::string verify_error;
        if (fs::exists(destination) && verify_object(sha256, size, nullptr, verify_error)) {
            std::error_code ignored;
            fs::remove(temp, ignored);
            return true;
        }
        std::error_code ignored;
        fs::remove(temp, ignored);
        error = "cannot publish cache object: " + ec.message();
        return false;
    }
    return true;
}

bool TaskCache::install_verified_object(const fs::path& source,
                                        const std::string& sha256, std::uint64_t size,
                                        std::string& error) const {
    if (!valid_sha256_hex(sha256)) { error = "invalid artifact digest"; return false; }
    if (!ensure_layout(error)) return false;
    if (!mark_cache_dirty(root_, namespace_id_, error)) return false;
    const fs::path destination = object_path(sha256);
    std::error_code ec;
    fs::create_directories(destination.parent_path(), ec);
    if (ec) { error = "cannot create cache object directory: " + ec.message(); return false; }
    if (fs::exists(destination, ec)) {
        std::string verify_error;
        if (verify_object(sha256, size, nullptr, verify_error)) {
            std::error_code ignored;
            fs::remove(source, ignored);
            return true;
        }
        std::error_code remove_ec;
        fs::remove(destination, remove_ec);
    }
    if (!fs::exists(destination, ec)) {
        std::error_code direct_ec;
        fs::rename(source, destination, direct_ec);
        if (!direct_ec) return true;
    }
    const fs::path temp = temp_path_in(tmp_dir(), "obj");
    std::error_code rename_ec;
    fs::rename(source, temp, rename_ec);
    if (rename_ec) {
        // Cross-device download directory: copy into the cache temporary area.
        std::ifstream in(source, std::ios::binary);
        if (!in) { error = "cannot read downloaded artifact"; return false; }
        std::ofstream out(temp, std::ios::binary | std::ios::trunc);
        if (!out) { error = "cannot write cache temporary object"; return false; }
        std::vector<char> buffer(kIoBufferSize);
        while (in) {
            in.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
            const auto got = in.gcount();
            if (got > 0) out.write(buffer.data(), got);
        }
        out.close();
        if (!in.eof() || !out) {
            std::error_code ignored;
            fs::remove(temp, ignored);
            error = "cannot copy downloaded artifact into cache";
            return false;
        }
        std::error_code ignored;
        fs::remove(source, ignored);
    }
    ec.clear();
    fs::rename(temp, destination, ec);
    if (ec) {
        std::string verify_error;
        if (fs::exists(destination) && verify_object(sha256, size, nullptr, verify_error)) {
            std::error_code ignored;
            fs::remove(temp, ignored);
            return true;
        }
        std::error_code ignored;
        fs::remove(temp, ignored);
        error = "cannot publish cache object: " + ec.message();
        return false;
    }
    return true;
}

bool TaskCache::materialize_object_to_temp(const std::string& sha256,
                                           const fs::path& destination_temp,
                                           std::uint64_t expected_size,
                                           std::uint64_t& bytes_read,
                                           std::string& error) const {
    bytes_read = 0;
    if (!valid_sha256_hex(sha256)) { error = "invalid artifact digest"; return false; }
    const fs::path source = object_path(sha256);
    std::ifstream in(source, std::ios::binary);
    if (!in) {
        error = "cached artifact is missing: " + sha256;
        return false;
    }
    std::error_code ec;
    fs::create_directories(destination_temp.parent_path(), ec);
    if (ec) { error = "cannot create restoration directory: " + ec.message(); return false; }
#ifdef __linux__
    {
        // Copy-on-write reflink from the immutable cache object: never hardlink,
        // because restored outputs are writable and must not mutate the cache.
        const int source_fd = ::open(source.c_str(), O_RDONLY | O_CLOEXEC);
        if (source_fd >= 0) {
            const int dest_fd = ::open(destination_temp.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
            if (dest_fd >= 0) {
                const int clone_result = ::ioctl(dest_fd, FICLONE, source_fd);
                const int clone_errno = errno;
                ::close(dest_fd);
                ::close(source_fd);
                if (clone_result == 0) {
                    const auto verified = nift::crypto::sha256_file(destination_temp);
                    if (verified.ok() && verified.size == expected_size &&
                        nift::crypto::sha256_hex(verified.digest) == sha256) {
                        bytes_read = verified.size;
                        return true;
                    }
                    std::error_code remove_ec;
                    fs::remove(destination_temp, remove_ec);
                } else {
                    std::error_code remove_ec;
                    fs::remove(destination_temp, remove_ec);
                    (void)clone_errno;
                }
            } else {
                ::close(source_fd);
            }
        }
    }
#endif
    std::ofstream out(destination_temp, std::ios::binary | std::ios::trunc);
    if (!out) {
        error = "cannot write restored artifact temporary file";
        return false;
    }
    nift::crypto::Sha256 hasher;
    std::vector<char> buffer(kIoBufferSize);
    std::uint64_t total = 0;
    while (in) {
        in.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
        const auto got = in.gcount();
        if (got > 0) {
            hasher.update(buffer.data(), static_cast<std::size_t>(got));
            out.write(buffer.data(), got);
            if (!out) break;
            total += static_cast<std::uint64_t>(got);
        }
    }
    out.close();
    const bool read_ok = in.eof();
    const std::string actual = nift::crypto::sha256_hex(hasher.finish());
    if (!read_ok || !out || total != expected_size || actual != sha256) {
        std::error_code ignored;
        fs::remove(destination_temp, ignored);
        if (!read_ok) error = "I/O error reading cached artifact";
        else if (actual != sha256) error = "cached artifact failed integrity verification";
        else error = "cached artifact size mismatch";
        return false;
    }
    bytes_read = total;
    return true;
}

bool TaskCache::verify_object(const std::string& sha256, std::uint64_t expected_size,
                              std::uint64_t* bytes_read, std::string& error) const {
    if (!valid_sha256_hex(sha256)) { error = "invalid artifact digest"; return false; }
    const auto result = nift::crypto::sha256_file(object_path(sha256));
    if (!result.ok()) {
        error = result.status == nift::crypto::Sha256FileStatus::NotFound
            ? "cached artifact is missing: " + sha256
            : "cannot read cached artifact: " + sha256;
        return false;
    }
    if (result.size != expected_size) {
        error = "cached artifact size mismatch: " + sha256;
        return false;
    }
    if (nift::crypto::sha256_hex(result.digest) != sha256) {
        error = "cached artifact failed integrity verification: " + sha256;
        return false;
    }
    if (bytes_read) *bytes_read += result.size;
    return true;
}

bool TaskCache::write_failure(const std::string& key, const FailureRecord& record,
                              std::string& error) const {
    if (!valid_sha256_hex(key)) { error = "invalid cache key"; return false; }
    if (!ensure_layout(error)) return false;
    json::Document d = json::Document::make_object();
    d["status"] = record.status;
    d["exitCode"] = record.exit_code;
    d["message"] = record.message;
    d["finished"] = std::to_string(record.finished_unix_ns);
    const fs::path path = failure_path(key);
    return save_json_file(path, d);
}

TaskCache::FailureRecord TaskCache::read_failure(const std::string& key) const {
    FailureRecord record;
    if (!valid_sha256_hex(key)) return record;
    json::Document d;
    std::string error;
    if (!load_json_file(failure_path(key), d, error) || !d.is_object()) return record;
    record.present = true;
    if (d.has("status") && d["status"].is_string()) record.status = d["status"].string;
    if (d.has("exitCode") && d["exitCode"].is_number()) record.exit_code = static_cast<int>(d["exitCode"].num);
    if (d.has("message") && d["message"].is_string()) record.message = d["message"].string;
    if (d.has("finished") && d["finished"].is_string()) {
        try { record.finished_unix_ns = std::stoll(d["finished"].string); } catch (...) {}
    } else if (d.has("finished") && d["finished"].is_number()) {
        record.finished_unix_ns = static_cast<long long>(d["finished"].num);
    }
    return record;
}

void TaskCache::clear_failure(const std::string& key) const {
    if (!valid_sha256_hex(key)) return;
    std::error_code ec;
    fs::remove(failure_path(key), ec);
}

TaskCache::Stats TaskCache::stats(std::string& error) const {
    Stats result;
    error.clear();
    std::error_code ec;
    const fs::path entries = entries_dir();
    std::set<std::string> objects;
    if (fs::exists(entries, ec)) {
        for (fs::recursive_directory_iterator it(entries, ec), end; !ec && it != end; it.increment(ec)) {
            if (!it->is_regular_file(ec) || it->path().extension() != ".json") continue;
            ++result.entries;
            std::error_code size_ec;
            result.entry_bytes += it->file_size(size_ec);
            const std::string key = it->path().stem().string();
            CacheManifest manifest;
            std::string load_error;
            if (valid_sha256_hex(key) && load_manifest_at(it->path(), key, manifest, load_error)) {
                for (const auto& entry : manifest.outputs)
                    if (entry.type == "file") objects.insert(entry.sha256);
            }
        }
        if (ec) { error = "cannot scan task cache entries: " + ec.message(); return result; }
    }
    for (const auto& sha : objects) {
        std::error_code size_ec;
        const auto bytes = fs::file_size(object_path(sha), size_ec);
        if (size_ec) continue;
        ++result.objects;
        result.object_bytes += bytes;
    }
    return result;
}

TaskCache::VerifyResult TaskCache::verify(bool include_objects, bool all_namespaces,
                                           const std::function<bool()>& cancelled) const {
    VerifyResult result;
    std::error_code ec;
    std::vector<fs::path> entry_dirs;
    if (all_namespaces) {
        const fs::path root_versions = root_ / "v1";
        if (fs::exists(root_versions, ec)) {
            for (fs::directory_iterator ns_it(root_versions, ec), ns_end;
                 !ec && ns_it != ns_end; ns_it.increment(ec)) {
                if (!ns_it->is_directory(ec)) continue;
                const std::string ns_name = ns_it->path().filename().string();
                if (ns_name == "objects" || ns_name == "locks" || ns_name == "tmp") continue;
                if (fs::exists(ns_it->path() / "entries", ec))
                    entry_dirs.push_back(ns_it->path() / "entries");
            }
        }
    } else {
        const fs::path entries = entries_dir();
        if (!fs::exists(entries, ec)) return result;
        entry_dirs.push_back(entries);
    }
    if (entry_dirs.empty()) return result;
    FileLock maintenance;
    std::string lock_error;
    if (!maintenance.try_lock(maintenance_lock_path(), LockMode::Shared, lock_error) &&
        !maintenance.lock(maintenance_lock_path(), LockMode::Shared, cancelled, lock_error)) {
        result.ok = false;
        result.problems.push_back("cannot lock task cache for verification: " + lock_error);
        return result;
    }
    for (const auto& entries : entry_dirs) {
        ec.clear();
        for (fs::recursive_directory_iterator it(entries, ec), end; !ec && it != end; it.increment(ec)) {
            if (cancelled && cancelled()) {
                result.ok = false;
                result.problems.push_back("cancelled");
                return result;
            }
            if (!it->is_regular_file(ec) || it->path().extension() != ".json") continue;
            const std::string filename = it->path().stem().string();
            CacheManifest manifest;
            std::string load_error;
            bool ok = valid_sha256_hex(filename) &&
                      load_manifest_at(it->path(), filename, manifest, load_error);
            if (ok) {
                for (const auto& entry : manifest.outputs) {
                    if (entry.type != "file") continue;
                    if (include_objects) {
                        std::string verify_error;
                        if (!verify_object(entry.sha256, entry.size, nullptr, verify_error)) {
                            ok = false;
                            result.problems.push_back(filename + ": " + verify_error);
                        }
                    } else if (!fs::exists(object_path(entry.sha256))) {
                        ok = false;
                        result.problems.push_back(filename + ": cached artifact is missing: " + entry.sha256);
                    }
                }
            } else {
                result.problems.push_back(it->path().filename().string() + ": " +
                                          (load_error.empty() ? "invalid cache manifest" : load_error));
            }
            ++result.checked_entries;
            if (include_objects) {
                for (const auto& entry : manifest.outputs)
                    if (entry.type == "file") ++result.checked_objects;
            }
            if (!ok) {
                result.ok = false;
                result.invalid_entries.push_back(filename);
            }
        }
    }
    if (ec) {
        result.ok = false;
        result.problems.push_back("cannot scan task cache: " + ec.message());
    }
    return result;
}

TaskCache::PruneResult TaskCache::prune(long long max_bytes, bool all_namespaces,
                                        std::string& error,
                                        const std::function<bool()>& cancelled,
                                        bool automatic) const {
    PruneResult result;
    error.clear();
    const auto is_cancelled = [&]() { return cancelled && cancelled(); };
    if (is_cancelled()) { error = "cancelled"; return result; }
    FileLock maintenance;
    if (!maintenance.try_lock(maintenance_lock_path(), LockMode::Exclusive, error)) {
        if (!error.empty()) return result;
        if (!maintenance.lock(maintenance_lock_path(), LockMode::Exclusive, cancelled, error))
            return result;
    }
    const long long requested_limit = max_bytes >= 0 ? max_bytes : max_bytes_;
    if (automatic && !all_namespaces && requested_limit > 0) {
        std::error_code marker_ec;
        const bool namespace_dirty = fs::exists(dirty_marker_path(root_, namespace_id_), marker_ec);
        const bool namespace_marker_error = static_cast<bool>(marker_ec);
        marker_ec.clear();
        const bool legacy_dirty = fs::exists(root_ / "v1" / "cache-dirty", marker_ec);
        const bool legacy_marker_error = static_cast<bool>(marker_ec);
        long long recorded_limit = -1;
        std::string recorded_fingerprint;
        std::string current_fingerprint;
        const bool fingerprint_ok = maintenance_fingerprint(root_, namespace_id_,
                                                            current_fingerprint);
        // Only trust the fast path when metadata lookups succeeded, no dirty
        // marker exists, readable versioned state matches the limit, and the
        // entries/objects layout metadata still matches the recorded state.
        // The last check conservatively detects writes by older/other binaries
        // (for example released v4.25) that do not maintain v4.26 dirty markers.
        if (!namespace_marker_error && !legacy_marker_error &&
            !namespace_dirty && !legacy_dirty && fingerprint_ok &&
            read_auto_prune_state(root_, namespace_id_, recorded_limit,
                                  recorded_fingerprint) &&
            recorded_limit == requested_limit &&
            recorded_fingerprint == current_fingerprint) {
            result.skipped = true;
            return result;
        }
    }
    struct EntryInfo {
        std::string namespace_id;
        std::string key;
        fs::path path;
        long long accessed = 0;
        std::uint64_t bytes = 0;
        std::set<std::string> objects;
    };
    std::vector<EntryInfo> entries;
    std::map<std::string, std::uint64_t> object_sizes;
    std::map<std::string, std::uint64_t> object_refs;
    const fs::path root_versions = root_ / "v1";
    std::error_code ec;
    auto scan_entries = [&](const fs::path& entries_dir_ns, const std::string& ns_name,
                            bool include) {
        if (!fs::exists(entries_dir_ns, ec)) return;
        for (fs::recursive_directory_iterator it(entries_dir_ns, ec), end;
             !ec && it != end; it.increment(ec)) {
            if (is_cancelled()) { error = "cancelled"; return; }
            if (!it->is_regular_file(ec) || it->path().extension() != ".json") continue;
            const std::string key = it->path().stem().string();
            EntryInfo info;
            info.namespace_id = ns_name;
            info.key = key;
            info.path = it->path();
            std::error_code size_ec;
            info.bytes = it->file_size(size_ec);
            const fs::path access = it->path().parent_path() / (key + ".access");
            const auto access_text = filesystem::read_file_checked(access);
            if (access_text) {
                try { info.accessed = std::stoll(*access_text); } catch (...) {}
            }
            CacheManifest manifest;
            std::string load_error;
            const bool manifest_ok = valid_sha256_hex(key) &&
                load_manifest_at(it->path(), key, manifest, load_error);
            if (manifest_ok) {
                for (const auto& entry : manifest.outputs) {
                    if (entry.type != "file") continue;
                    if (info.objects.insert(entry.sha256).second)
                        ++object_refs[entry.sha256];
                }
            }
            if (include && manifest_ok) entries.push_back(std::move(info));
        }
    };
    if (fs::exists(root_versions, ec)) {
        for (fs::directory_iterator ns_it(root_versions, ec), ns_end;
             !ec && ns_it != ns_end; ns_it.increment(ec)) {
            if (!ns_it->is_directory(ec)) continue;
            const std::string ns_name = ns_it->path().filename().string();
            if (ns_name == "objects" || ns_name == "locks" || ns_name == "tmp") continue;
            scan_entries(ns_it->path() / "entries", ns_name,
                         all_namespaces || ns_name == namespace_id_);
            if (!error.empty()) return result;
        }
    }
    const fs::path objects = objects_dir();
    if (fs::exists(objects, ec)) {
        for (fs::recursive_directory_iterator it(objects, ec), end;
             !ec && it != end; it.increment(ec)) {
            if (!it->is_regular_file(ec)) continue;
            std::error_code size_ec;
            object_sizes[it->path().filename().string()] = it->file_size(size_ec);
        }
    }
    // Maintenance holds the exclusive lock, so no publication or restoration
    // can be in flight. Temporary files left by interrupted cache operations
    // are unreachable; remove them.
    const fs::path tmp = tmp_dir();
    if (fs::exists(tmp, ec)) {
        for (fs::directory_iterator it(tmp, ec), end; !ec && it != end; it.increment(ec)) {
            if (is_cancelled()) { error = "cancelled"; return result; }
            std::error_code size_ec;
            const auto bytes = it->is_regular_file(ec) ? it->file_size(size_ec) : 0;
            std::error_code remove_ec;
            fs::remove(it->path(), remove_ec);
            if (!remove_ec) result.freed_bytes += bytes;
        }
        ec.clear();
    }
    // Remove objects not referenced by any valid manifest first.
    for (const auto& item : object_sizes) {
        if (object_refs.count(item.first)) continue;
        std::error_code remove_ec;
        if (fs::remove(object_path(item.first), remove_ec) && !remove_ec) {
            ++result.removed_objects;
            result.freed_bytes += item.second;
        }
    }
    std::map<std::string, std::uint64_t> candidate_object_refs;
    std::uint64_t total = 0;
    for (const auto& info : entries) {
        total += info.bytes;
        for (const auto& sha : info.objects) {
            if (candidate_object_refs[sha]++ == 0) {
                const auto size_it = object_sizes.find(sha);
                if (size_it != object_sizes.end()) total += size_it->second;
            }
        }
    }
    const long long effective_limit = max_bytes >= 0 ? max_bytes : max_bytes_;
    if (effective_limit > 0 && total > static_cast<std::uint64_t>(effective_limit)) {
        std::sort(entries.begin(), entries.end(), [](const EntryInfo& a, const EntryInfo& b) {
            if (a.accessed != b.accessed) return a.accessed < b.accessed;
            if (a.namespace_id != b.namespace_id) return a.namespace_id < b.namespace_id;
            return a.key < b.key;
        });
        for (const auto& info : entries) {
            if (total <= static_cast<std::uint64_t>(effective_limit)) break;
            if (is_cancelled()) { error = "cancelled"; return result; }
            const fs::path key_lock = locks_dir() / info.namespace_id / (info.key + ".lock");
            FileLock lock;
            std::string lock_error;
            if (!lock.try_lock(key_lock, LockMode::Exclusive, lock_error)) {
                if (!lock_error.empty())
                    result.warnings.push_back("skipping " + info.key + ": " + lock_error);
                else
                    result.warnings.push_back("skipping in-flight cache entry " + info.key);
                continue;
            }
            std::error_code remove_ec;
            const bool removed = fs::remove(info.path, remove_ec);
            if (removed && !remove_ec) {
                ++result.removed_entries;
                result.freed_bytes += info.bytes;
                if (total >= info.bytes) total -= info.bytes;
                else total = 0;
                std::error_code ignored;
                fs::remove(info.path.parent_path() / (info.key + ".access"), ignored);
                for (const auto& sha : info.objects) {
                    auto candidate = candidate_object_refs.find(sha);
                    if (candidate != candidate_object_refs.end() && candidate->second > 0) {
                        --candidate->second;
                        if (candidate->second == 0) {
                            const auto size_it = object_sizes.find(sha);
                            if (size_it != object_sizes.end()) {
                                if (total >= size_it->second) total -= size_it->second;
                                else total = 0;
                            }
                        }
                    }
                    auto ref = object_refs.find(sha);
                    if (ref == object_refs.end()) continue;
                    if (ref->second > 0) --ref->second;
                    if (ref->second != 0) continue;
                    const auto size_it = object_sizes.find(sha);
                    if (size_it == object_sizes.end()) continue;
                    std::error_code object_ec;
                    if (fs::remove(object_path(sha), object_ec) && !object_ec) {
                        ++result.removed_objects;
                        result.freed_bytes += size_it->second;
                    }
                }
            }
            lock.unlock();
        }
    }
    if (ec && error.empty()) {
        error = "cannot scan task cache: " + ec.message();
        return result;
    }
    const bool budget_satisfied = effective_limit <= 0 ||
        total <= static_cast<std::uint64_t>(effective_limit);
    if (result.warnings.empty() && budget_satisfied) {
        if (!write_auto_prune_state(root_, namespace_id_, effective_limit,
                                    all_namespaces))
            result.warnings.push_back("cannot write task cache maintenance state");
    }
    return result;
}

bool TaskCache::clean(bool all_namespaces, std::string& error,
                      const std::function<bool()>& cancelled) const {
    error.clear();
    const auto is_cancelled = [&]() { return cancelled && cancelled(); };
    if (is_cancelled()) { error = "cancelled"; return false; }
    FileLock maintenance;
    if (!maintenance.try_lock(maintenance_lock_path(), LockMode::Exclusive, error)) {
        if (!error.empty()) return false;
        if (!maintenance.lock(maintenance_lock_path(), LockMode::Exclusive, cancelled, error))
            return false;
    }
    if (all_namespaces) {
        if (!clear_all_maintenance_state(root_)) {
            std::error_code marker_ec;
            std::ofstream marker(root_ / "v1" / "cache-dirty",
                                 std::ios::binary | std::ios::trunc);
            if (marker) marker << "1\n";
        }
    } else {
        clear_namespace_maintenance_state(root_, namespace_id_);
    }
    std::error_code ec;
    const fs::path root_versions = root_ / "v1";
    if (fs::exists(root_versions, ec)) {
        for (fs::directory_iterator ns_it(root_versions, ec), ns_end; !ec && ns_it != ns_end; ns_it.increment(ec)) {
            if (is_cancelled()) { error = "cancelled"; return false; }
            if (!ns_it->is_directory(ec)) continue;
            const std::string ns_name = ns_it->path().filename().string();
            if (ns_name == "objects" || ns_name == "locks" || ns_name == "tmp") continue;
            if (!all_namespaces && ns_name != namespace_id_) continue;
            std::error_code remove_ec;
            fs::remove_all(ns_it->path() / "entries", remove_ec);
            fs::remove_all(ns_it->path() / "failures", remove_ec);
        }
        std::set<std::string> referenced;
        for (fs::directory_iterator ns_it(root_versions, ec), ns_end; !ec && ns_it != ns_end; ns_it.increment(ec)) {
            if (is_cancelled()) { error = "cancelled"; return false; }
            if (!ns_it->is_directory(ec)) continue;
            const std::string ns_name = ns_it->path().filename().string();
            if (ns_name == "objects" || ns_name == "locks" || ns_name == "tmp") continue;
            const fs::path entries_dir_ns = ns_it->path() / "entries";
            if (!fs::exists(entries_dir_ns, ec)) continue;
            for (fs::recursive_directory_iterator it(entries_dir_ns, ec), end; !ec && it != end; it.increment(ec)) {
                if (!it->is_regular_file(ec) || it->path().extension() != ".json") continue;
                const std::string key = it->path().stem().string();
                CacheManifest manifest;
                std::string load_error;
                if (!valid_sha256_hex(key) || !load_manifest_at(it->path(), key, manifest, load_error)) continue;
                for (const auto& entry : manifest.outputs)
                    if (entry.type == "file") referenced.insert(entry.sha256);
            }
        }
        const fs::path objects = objects_dir();
        if (fs::exists(objects, ec)) {
            for (fs::recursive_directory_iterator it(objects, ec), end; !ec && it != end; it.increment(ec)) {
                if (is_cancelled()) { error = "cancelled"; return false; }
                if (!it->is_regular_file(ec)) continue;
                if (referenced.count(it->path().filename().string())) continue;
                std::error_code remove_ec;
                fs::remove(it->path(), remove_ec);
            }
        }
        if (all_namespaces) {
            std::error_code remove_ec;
            fs::remove_all(objects, remove_ec);
            fs::remove_all(tmp_dir(), remove_ec);
        }
    }
    if (ec) { error = "cannot clean task cache: " + ec.message(); return false; }
    return true;
}

bool TaskCache::invalid_namespace(std::string& error) const {
    if (namespace_id_.empty() || namespace_id_.find("..") != std::string::npos ||
        namespace_id_.find('/') != std::string::npos ||
        namespace_id_.find('\\') != std::string::npos) {
        error = "invalid task cache namespace";
        return true;
    }
    return false;
}

} // namespace nift::tasks
