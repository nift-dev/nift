#pragma once
#include "TaskDefinition.h"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace nift::tasks {

inline constexpr int kTaskCacheSchemaVersion = 1;
inline constexpr int kTaskStateSchemaVersion = 1;
inline constexpr const char* kTaskKeyDomain = "nift-task-key-v1";

struct InputEntry {
    std::string type = "file";   // file, directory, symlink
    std::uint64_t size = 0;
    unsigned mode = 0;
    std::string sha256;
    std::string link_target;
};

struct OutputEntry {
    std::string path;
    std::string type = "file";  // file, directory, symlink
    std::uint64_t size = 0;
    std::string sha256;
    unsigned mode = 0;
    std::string link_target;
    bool link_directory = false;
    // Local incremental signature only; never part of portable cache identity.
    std::string local_mtime;
};

struct TaskState {
    int schema = kTaskStateSchemaVersion;
    std::string task;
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
    std::map<std::string, InputEntry> inputs;
    std::vector<std::string> observed_inputs;
    std::vector<std::string> observed_outputs;
    std::vector<OutputEntry> outputs;
    std::string last_success_unix;
    long long last_duration_ms = 0;
};

struct CacheManifest {
    int schema = kTaskCacheSchemaVersion;
    std::string key;
    std::string task;
    std::string platform;
    std::string command_sha;
    std::string config_sha;
    long long original_duration_ms = 0;
    int exit_code = 0;
    bool outputless = true;
    std::vector<OutputEntry> outputs;
    std::string stdout_log;
    std::string stderr_log;
    bool stdout_truncated = false;
    bool stderr_truncated = false;
    std::string created_unix;
    std::string signature_alg;
    std::string signature;
};

enum class LockMode { Shared, Exclusive };

class FileLock {
public:
    FileLock();
    ~FileLock();
    FileLock(const FileLock&) = delete;
    FileLock& operator=(const FileLock&) = delete;
    FileLock(FileLock&& other) noexcept;
    FileLock& operator=(FileLock&& other) noexcept;

    // Non-blocking single attempt. Returns false with error empty when the
    // lock is currently held elsewhere; returns false with error set on an I/O
    // failure.
    bool try_lock(const std::filesystem::path& path, LockMode mode, std::string& error);
    // Polls until acquired or cancelled() returns true.
    bool lock(const std::filesystem::path& path, LockMode mode,
              const std::function<bool()>& cancelled, std::string& error);
    void unlock();
    bool held() const;
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

class TaskCache {
public:
    TaskCache(std::filesystem::path root, bool explicitly_shared, std::string namespace_id,
              long long max_bytes);

    const std::filesystem::path& root() const { return root_; }
    bool explicitly_shared() const { return explicitly_shared_; }
    const std::string& namespace_id() const { return namespace_id_; }
    long long max_bytes() const { return max_bytes_; }
    std::string source_name() const { return explicitly_shared_ ? "shared-local" : "project-cache"; }

    std::filesystem::path namespace_root() const;
    std::filesystem::path entries_dir() const;
    std::filesystem::path objects_dir() const;
    std::filesystem::path locks_dir() const;
    std::filesystem::path failures_dir() const;
    std::filesystem::path tmp_dir() const;
    std::filesystem::path maintenance_lock_path() const;
    std::filesystem::path entry_path(const std::string& key) const;
    std::filesystem::path entry_access_path(const std::string& key) const;
    std::filesystem::path object_path(const std::string& sha) const;
    std::filesystem::path key_lock_path(const std::string& key) const;
    std::filesystem::path failure_path(const std::string& key) const;

    bool ensure_layout(std::string& error) const;
    bool load_manifest(const std::string& key, CacheManifest& manifest, std::string& error) const;
    static bool parse_manifest_text(const std::string& text, const std::string& key,
                                    CacheManifest& manifest, std::string& error);
    static std::string serialize_manifest(const CacheManifest& manifest);
    bool write_manifest(const CacheManifest& manifest, std::string& error) const;
    bool remove_entry(const std::string& key, std::string& error) const;
    bool touch_entry(const std::string& key, long long unix_seconds,
                     std::string& error) const;
    long long entry_access_time(const std::string& key) const;

    // Copy a regular file into content-addressed storage in one read pass.
    // Returns the content sha256 and size. Existing objects are reused.
    bool store_object_from_file(const std::filesystem::path& source,
                                std::string& sha256, std::uint64_t& size,
                                std::string& error) const;
    bool install_verified_object(const std::filesystem::path& source,
                                 const std::string& sha256, std::uint64_t size,
                                 std::string& error) const;
    // Hash and copy an object to a temporary destination path, verifying the
    // expected content digest and size. The destination is created atomically
    // as a temp sibling when `destination` is given; callers rename it.
    bool materialize_object_to_temp(const std::string& sha256,
                                    const std::filesystem::path& destination_temp,
                                    std::uint64_t expected_size,
                                    std::uint64_t& bytes_read,
                                    std::string& error) const;
    bool verify_object(const std::string& sha256, std::uint64_t expected_size,
                       std::uint64_t* bytes_read, std::string& error) const;

    struct FailureRecord {
        bool present = false;
        std::string status;
        int exit_code = 0;
        std::string message;
        long long finished_unix_ns = 0;
    };
    bool write_failure(const std::string& key, const FailureRecord& record,
                       std::string& error) const;
    FailureRecord read_failure(const std::string& key) const;
    void clear_failure(const std::string& key) const;

    struct Stats {
        std::uint64_t entries = 0;
        std::uint64_t objects = 0;
        std::uint64_t object_bytes = 0;
        std::uint64_t entry_bytes = 0;
    };
    Stats stats(std::string& error) const;
    struct VerifyResult {
        bool ok = true;
        std::uint64_t checked_entries = 0;
        std::uint64_t checked_objects = 0;
        std::vector<std::string> problems;
        std::vector<std::string> invalid_entries;
    };
    VerifyResult verify(bool include_objects = true, bool all_namespaces = false,
                        const std::function<bool()>& cancelled = {}) const;
    struct PruneResult {
        std::uint64_t removed_entries = 0;
        std::uint64_t removed_objects = 0;
        std::uint64_t freed_bytes = 0;
        bool skipped = false;
        std::vector<std::string> warnings;
    };
    // max_bytes < 0 uses the configured limit; 0 disables the limit; >0 overrides it.
    PruneResult prune(long long max_bytes, bool all_namespaces, std::string& error,
                      const std::function<bool()>& cancelled = {},
                      bool automatic = false) const;
    bool clean(bool all_namespaces, std::string& error,
               const std::function<bool()>& cancelled = {}) const;
    bool invalid_namespace(std::string& error) const;

private:
    std::filesystem::path root_;
    bool explicitly_shared_;
    std::string namespace_id_;
    long long max_bytes_;
};

std::string task_namespace_for(const std::filesystem::path& root,
                               const std::string& configured);
std::string task_cache_source_directory(const std::filesystem::path& root,
                                        const std::string& configured);
std::string task_cache_worktree_shared_directory(const std::filesystem::path& root);

} // namespace nift::tasks
