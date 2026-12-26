#pragma once
#include "Types.h"

#include <cstddef>
#include <filesystem>
#include <string>
#include <vector>

// The single implementation of Nift project-read semantics, shared by the CLI
// (ProjectInfo) and the SSR layer (ProjectState).
//
// Everything here is pure: the functions read only their arguments, touch the
// filesystem only through reads (no writes, ever), and report failures through
// error strings rather than printing. Build/write/watch/hash responsibilities
// deliberately stay above this layer, in ProjectInfo.
//
// PA1b convergence: ProjectInfo::load_config/load_tracking and all path
// geometry delegate here, so there is exactly one implementation of config
// parsing/validation, tracking parsing/validation, tracked-name rules and path
// geometry rather than two copies kept in agreement by tests.
namespace project_read {

// Path geometry. These are the exact geometry the CLI applies; both the
// snapshot loader (validation of derived paths) and the public accessors use
// them, so geometry is defined once.
std::string mapped_name(const TrackedInfo& info);
std::filesystem::path content_path_of(const std::filesystem::path& root, const Config& config,
                                      const TrackedInfo& info);
std::filesystem::path output_path_of(const std::filesystem::path& root, const Config& config,
                                     const TrackedInfo& info);
std::filesystem::path pagination_output_path_of(const std::filesystem::path& root, const Config& config,
                                                const TrackedInfo& info, std::size_t page);
std::string relative_of(const std::filesystem::path& root, const std::filesystem::path& path);

// Validation predicates for config/tracking names.
bool valid_contract_name(const std::string& name);
bool reserved_contract_name(const std::string& name);
bool valid_tracked_name(const std::string& name);

// Pure config/tracking parsing and validation. On failure returns false with a
// non-empty error (message text matches the CLI's console output, without the
// ".nift/config.json: " path prefix the CLI adds).
bool load_config(const std::filesystem::path& root, Config& config, std::string& error);
bool load_tracking(const std::filesystem::path& root, const Config& config,
                   std::vector<TrackedInfo>& tracked, std::string& error,
                   std::string* pending_sidecar_cache = nullptr);
// Fast targeted lookup for large projects with a validated v3 tracked cache.
// Returns false when the cache cannot be trusted or does not apply, in which
// case the caller falls back to load_tracking(). On success `entries` holds
// the requested tracked entries that exist (missing names are simply absent)
// and `total_count` is the complete project tracked count.
bool load_tracked_targets(const std::filesystem::path& root, const Config& config,
                          const std::vector<std::string>& requested_names,
                          std::vector<TrackedInfo>& entries,
                          std::size_t& total_count, std::string& error);
// Batch form aligned with requested_names: entries[i] is the tracked entry for
// name i and found_flags[i] is 1 when it exists. One cache/overlay validation
// and descriptor serves the whole batch.
bool load_tracked_targets_batch(const std::filesystem::path& root, const Config& config,
                                const std::vector<std::string>& requested_names,
                                std::vector<TrackedInfo>& entries,
                                std::vector<unsigned char>& found_flags,
                                std::size_t& total_count, std::string& error);
// Discover per-page build sidecars for a partial tracked-entry set, matching
// the full loader's discovery rules for only those entries' content parents.
bool discover_target_hooks(const std::filesystem::path& root, const Config& config,
                           std::vector<TrackedInfo>& tracked, std::string& error);

// Transactional tracking mutation overlay (large-project indexed cache).
// Add/delete operations append to a bounded layout log over the existing
// tracked cache instead of reparsing/rewriting the whole registry. The JSON
// mirror is patched in place; callers fall back to save_tracking() when the
// base cache/layout is unavailable or the mutation is not incremental.
struct TrackingMutation {
    enum class Kind : std::uint8_t { Add, Remove };
    Kind kind = Kind::Add;
    TrackedInfo info;
};
bool mutate_tracking_registry(const std::filesystem::path& root, const Config& config,
                              const std::vector<TrackingMutation>& mutations,
                              std::string* error = nullptr, bool* unsupported = nullptr);
// Durable locked replacement of the canonical tracked registry (used for
// full-registry fallback when the incremental overlay cannot apply).
bool write_tracking_document(const std::filesystem::path& root, const std::string& contents,
                             std::string* error = nullptr);
bool tracking_template_conflicts(const std::filesystem::path& root, const Config& config,
                                 const TrackedInfo& info);
void clear_tracking_overlay(const std::filesystem::path& root);
bool lookup_tracking_entry(const std::filesystem::path& root, const Config& config,
                           const std::string& name, TrackedInfo& out, bool& found,
                           std::size_t* total_count = nullptr);
bool tracking_conflicts_with_path(const std::filesystem::path& root, const Config& config,
                                  const TrackedInfo& candidate, const std::string& ignored_name,
                                  bool& conflict, bool& indexed_ok);
// Names (the mapped name and its path aliases) that must be absent for a
// lightweight add to avoid a tracked path conflict. Returns false when the
// candidate is outside the indexed-add contract and needs the full path.
bool tracking_conflict_lookup_names(const TrackedInfo& candidate,
                                    std::vector<std::string>& names);
bool tracking_index_available(const std::filesystem::path& root, const Config& config);
bool tracking_overlay_metadata_matches(const std::filesystem::path& root, const Config& config,
                                       std::size_t page_cache_count);

} // namespace project_read
