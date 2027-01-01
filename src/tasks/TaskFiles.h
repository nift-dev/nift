#pragma once
#include "TaskCache.h"
#include "TaskDefinition.h"

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace nift::tasks {

bool pattern_has_wildcard(const std::string& pattern);
bool match_relative_pattern(const std::string& pattern, const std::string& path);
bool output_path_allowed(const std::vector<std::string>& patterns, const std::string& path);
bool path_is_excluded(const std::vector<std::string>& patterns, const std::string& path);
bool input_pattern_matches(const std::string& pattern, const std::string& path);
bool input_paths_for_task(const std::vector<std::string>& patterns, const std::string& path);

std::string host_platform_signature();
std::string file_mtime_signature(const std::filesystem::path& path);
std::string file_metadata_signature(const std::filesystem::path& path);

struct CachedFileHash {
    std::string signature;
    std::string sha256;
    std::uint64_t size = 0;
};

class SharedInputHashCache {
public:
    bool lookup(const std::string& key, const std::string& signature, CachedFileHash& value);
    void store(const std::string& key, const std::string& signature,
               const std::string& sha256, std::uint64_t size);
    void clear();
    void load(const std::filesystem::path& path);
    bool save(const std::filesystem::path& path);
    bool dirty() const;
    std::size_t size() const;
private:
    mutable std::mutex mutex_;
    std::map<std::string, CachedFileHash> entries_;
    bool dirty_ = false;
    std::uint64_t generation_ = 0;
};

class SharedInputPatternCache {
public:
    bool lookup(const std::string& key,
                std::shared_ptr<const std::map<std::string, InputEntry>>& value);
    void store(const std::string& key,
               std::shared_ptr<const std::map<std::string, InputEntry>> value);
    void clear();
private:
    std::mutex mutex_;
    std::map<std::string, std::shared_ptr<const std::map<std::string, InputEntry>>> entries_;
    std::size_t total_entries_ = 0;
};

bool collect_inputs(const std::filesystem::path& root, const TaskDefinition& task,
                    std::map<std::string, InputEntry>& entries, std::string& error,
                    const std::filesystem::path& excluded_cache_root = {},
                    SharedInputHashCache* hash_cache = nullptr,
                    SharedInputPatternCache* pattern_cache = nullptr);

enum class SnapshotStatus { Ok, MissingLiteralOutput, Unsafe, IoError };

SnapshotStatus collect_outputs(const std::filesystem::path& root, const TaskDefinition& task,
                               TaskCache* cache, bool publish_objects,
                               std::vector<OutputEntry>& entries, std::uint64_t& bytes_written,
                               std::string& error, std::string& skip_reason,
                               const std::filesystem::path& excluded_cache_root = {});

bool outputs_match_state(const std::filesystem::path& root,
                         const std::vector<OutputEntry>& outputs,
                         std::string& reason_path, std::string& reason_type);

void refresh_output_signatures(const std::filesystem::path& root,
                               std::vector<OutputEntry>& outputs);

bool validate_and_sort_manifest_outputs(const TaskDefinition& task,
                                        const std::vector<OutputEntry>& outputs,
                                        std::string& error);

bool validate_manifest_outputs(const TaskDefinition& task, const CacheManifest& manifest,
                               std::string& error);

bool restore_outputs(const std::filesystem::path& root, const TaskDefinition& task,
                     const CacheManifest& manifest, TaskCache& cache,
                     const std::vector<OutputEntry>& previous_outputs,
                     std::uint64_t& artifacts_restored,
                     std::uint64_t& bytes_read, std::uint64_t& bytes_written,
                     std::string& error,
                     const std::function<bool()>& cancelled = {},
                     int restore_workers = 0);

bool remove_stale_outputs(const std::filesystem::path& root, const TaskDefinition& task,
                          const std::vector<OutputEntry>& previous_outputs,
                          const std::vector<OutputEntry>& current_outputs,
                          std::string& error);

bool remove_and_clean_output(const std::filesystem::path& root, const std::string& relative_path,
                             bool allow_directory, std::string& error);

} // namespace nift::tasks
