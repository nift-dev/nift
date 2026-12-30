#pragma once
#include "TaskCache.h"
#include "TaskDefinition.h"

#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace nift::tasks {

bool pattern_has_wildcard(const std::string& pattern);
bool match_relative_pattern(const std::string& pattern, const std::string& path);
bool output_path_allowed(const std::vector<std::string>& patterns, const std::string& path);

std::string host_platform_signature();
std::string file_mtime_signature(const std::filesystem::path& path);

bool collect_inputs(const std::filesystem::path& root, const TaskDefinition& task,
                    std::map<std::string, InputEntry>& entries, std::string& error,
                    const std::filesystem::path& excluded_cache_root = {});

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

bool validate_manifest_outputs(const TaskDefinition& task, const CacheManifest& manifest,
                               std::string& error);

bool restore_outputs(const std::filesystem::path& root, const TaskDefinition& task,
                     const CacheManifest& manifest, TaskCache& cache,
                     const std::vector<OutputEntry>& previous_outputs,
                     std::uint64_t& artifacts_restored,
                     std::uint64_t& bytes_read, std::uint64_t& bytes_written,
                     std::string& error,
                     const std::function<bool()>& cancelled = {});

bool remove_stale_outputs(const std::filesystem::path& root, const TaskDefinition& task,
                          const std::vector<OutputEntry>& previous_outputs,
                          const std::vector<OutputEntry>& current_outputs,
                          std::string& error);

bool remove_and_clean_output(const std::filesystem::path& root, const std::string& relative_path,
                             bool allow_directory, std::string& error);

} // namespace nift::tasks
