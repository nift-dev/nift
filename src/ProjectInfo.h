#pragma once
#include "ProjectOwnership.h"
#include "Types.h"
#include "HierarchyIndex.h"
#include "ProjectRead.h"
#include "FileSystem.h"
#include <array>
#include <atomic>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <memory>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>
#include <unordered_map>
#include <unordered_set>

class WatchList;
namespace niftid { struct Catalogue; }
namespace filesystem { struct DependencyStatus; struct DependencyTime; }
namespace json { class Document; }
namespace nift { class RuntimeValue; }
namespace content_model { struct Model; }

// feature-site-dx: site-check results recorded in a page's build metadata.
struct PageSiteRecord {
    std::size_t unknown_values = 0;          // literal unknown $[...] values
    std::vector<std::string> warnings;       // "file:line:col: message [kind]"
};

struct HybridRefreshRecord {
    std::array<unsigned char, 16> identity{};
    std::string stamps;
};

class ProjectInfo {
public:
    // Runtime 2.0 CP02: listing fingerprints computed at most once per build
    // or status run (cleared by reset_build_caches).
    std::string listing_fingerprint_cached(const std::string& key) const;
    std::filesystem::path root;
    Config config;
    std::vector<TrackedInfo> tracked;
    bool has_build_dependencies = false;
    std::string target_ = "native";

    ProjectInfo();
    ~ProjectInfo();

    bool open();
    bool open_targeted(const std::vector<std::string>& names);
    // Try the read-only global validation fast path: validate tracked.json via
    // the tracked-cache header witness and page-cache dependency metadata
    // without materialising the full tracked registry. Returns false when the
    // project does not qualify; callers must fall back to open().
    bool open_authoritative_fast();
    bool authoritative_fast_loaded() const { return authoritative_fast_loaded_; }
    std::size_t tracked_count() const { return partial_tracked_ ? total_tracked_count_ : tracked.size(); }
    // Validate every authoritative page without materialising TrackedInfo.
    // Returns true only when no page needs rebuilding and no unsupported
    // condition was found; on false the caller materialises the full registry
    // and re-runs ordinary validation.
    bool authoritative_fast_validate();
    bool open_for_tracking_mutations();
    bool lightweight_tracking() const { return lightweight_tracking_; }
    bool lightweight_lookup(const std::string& name, TrackedInfo& out, bool& found,
                            std::size_t* total_count = nullptr) const;
    bool lightweight_lookup_batch(const std::vector<std::string>& names,
                                  std::vector<TrackedInfo>& entries,
                                  std::vector<unsigned char>& found,
                                  std::size_t* total_count = nullptr) const;
    bool lightweight_conflict(const TrackedInfo& candidate, bool& conflict, bool& indexed_ok) const;
    bool lightweight_mutate(const std::vector<project_read::TrackingMutation>& mutations,
                            std::string* error = nullptr, bool* unsupported = nullptr) const;
    bool prune_failed_names(const std::vector<std::string>& removed) const;
    bool load_config();
    bool load_tracking();
    bool save_tracking() const;
    void note_tracked_added(const TrackedInfo& info);
    void note_tracked_removed(const TrackedInfo& info);
    void clear_pending_tracking_mutations() const;

    // Build-scoped, thread-safe lazy copy of the read-only project model
    // (project.files / content / schemas / taxonomies). Built at most once per
    // build and shared by every page render instead of being reconstructed per
    // page (which was quadratic in the number of tracked files).
    std::shared_ptr<const nift::RuntimeValue> runtime_project_value() const;
    void refresh_project_fingerprint() const;
    std::shared_ptr<const content_model::Model> content_model_value() const;
    std::shared_ptr<const HierarchyIndex> hierarchy_index() const;
    std::string refresh_hierarchy_fingerprint() const;

    TrackedInfo* find(const std::string& name);
    const TrackedInfo* find(const std::string& name) const;
    bool conflicts_with_tracked_path(const TrackedInfo& candidate, const std::string& ignored_name = {}) const;
    void invalidate_tracked_index();

    std::filesystem::path content_path(const TrackedInfo& info) const;
    std::filesystem::path output_path(const TrackedInfo& info) const;
    std::filesystem::path pagination_output_path(const TrackedInfo& info, std::size_t page) const;
    std::filesystem::path info_path(const TrackedInfo& info) const;
#ifndef _WIN32
    // POSIX fast paths avoid constructing/splitting std::filesystem::path for
    // the millions of per-page metadata/dependency checks in large builds.
    // They return an empty string when config paths are non-trivial so the
    // existing lexical-normalisation path remains the fallback.
    std::string content_relative_fast(const TrackedInfo& info) const;
    std::string output_relative_fast(const TrackedInfo& info) const;
    bool content_relative_fast_into(const TrackedInfo& info, std::string& out) const;
    bool output_relative_fast_into(const TrackedInfo& info, std::string& out) const;
    std::string content_path_fast(const TrackedInfo& info) const;
    std::string output_path_fast(const TrackedInfo& info) const;
    std::string info_path_fast(const TrackedInfo& info) const;
#endif
    std::string relative(const std::filesystem::path& path) const;
    const std::string* read_shared_source(const std::filesystem::path& path) const;
    std::uint64_t observed_source_hash(const std::string* bytes) const;
    bool observed_source_status(const std::string* bytes, filesystem::DependencyStatus& status) const;
    std::shared_ptr<const json::Document> read_shared_json(const std::filesystem::path& path, std::string& error) const;
    std::shared_ptr<const nift::RuntimeValue> read_shared_runtime_json(const std::filesystem::path& path, std::string& error) const;

    // Per-invocation dependency metadata cache. Each change-detection worker
    // owns one cache: shared templates/assets are checked once per worker and
    // unique content paths never contend on a global lock.
    struct DependencyStatusCache {
        struct Entry {
            std::uint64_t hash = 0;
            std::string key;
            filesystem::DependencyStatus status;
            bool occupied = false;
        };
        struct PointerEntry {
            const char* data = nullptr;
            std::uint32_t size = 0;
            bool occupied = false;
            bool observed_simple = false;
            bool stable = false;
            std::string key;
            filesystem::DependencyStatus status;
        };
        std::vector<Entry> slots;
        std::vector<PointerEntry> pointer_slots;
        std::size_t count = 0;
        std::vector<std::uint64_t> seen;
        std::string last_content_parent;
        bool last_content_parent_valid = false;
        bool last_content_skip = false;
        std::string last_output_parent;
        bool last_output_parent_valid = false;
        bool last_output_checked = false;
        static std::uint64_t hash_key(std::string_view key) {
            const char* data = key.data();
            const std::size_t size = key.size();
            auto rotl = [](std::uint64_t v, unsigned n) { return (v << n) | (v >> (64 - n)); };
            auto mix = [](std::uint64_t v) {
                v ^= v >> 33; v *= 0xff51afd7ed558ccdull; v ^= v >> 33;
                return v;
            };
            std::uint64_t h1 = 0x243f6a8885a308d3ull ^ size;
            std::uint64_t h2 = 0x13198a2e03707344ull + (static_cast<std::uint64_t>(size) << 1);
            std::uint64_t h3 = 0xa4093822299f31d0ull ^ (static_cast<std::uint64_t>(size) << 7);
            std::uint64_t h4 = 0x082efa98ec4e6c89ull + (static_cast<std::uint64_t>(size) >> 1);
            std::size_t i = 0;
            while (i + 32 <= size) {
                std::uint64_t w1 = 0, w2 = 0, w3 = 0, w4 = 0;
                std::memcpy(&w1, data + i, 8);
                std::memcpy(&w2, data + i + 8, 8);
                std::memcpy(&w3, data + i + 16, 8);
                std::memcpy(&w4, data + i + 24, 8);
                h1 = rotl((h1 ^ w1) * 0xbf58476d1ce4e5b9ull, 31);
                h2 = rotl((h2 ^ w2) * 0x94d049bb133111ebull, 29);
                h3 = rotl((h3 ^ w3) * 0xd6e8feb86659fd93ull, 27);
                h4 = rotl((h4 ^ w4) * 0x9e3779b97f4a7c15ull, 23);
                i += 32;
            }
            while (i + 8 <= size) {
                std::uint64_t word = 0;
                std::memcpy(&word, data + i, sizeof(word));
                h1 = rotl((h1 ^ word) * 0xbf58476d1ce4e5b9ull, 31);
                i += 8;
            }
            if (i < size) {
                std::uint64_t tail = 0;
                std::memcpy(&tail, data + i, size - i);
                h2 = rotl((h2 ^ tail) * 0xc4ceb9fe1a85ec53ull, 37);
            }
            return mix((h1 ^ rotl(h2, 7)) + mix(h3 ^ rotl(h4, 17)) + size);
        }
        static std::size_t pointer_slot_index(const char* data, std::size_t size) {
            std::uint64_t v = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(data)) ^
                (static_cast<std::uint64_t>(size) * 0x9e3779b97f4a7c15ull);
            v ^= v >> 33;
            v *= 0xff51afd7ed558ccdull;
            v ^= v >> 33;
            return static_cast<std::size_t>(v) & 255u;
        }
        void remember_pointer(std::string_view key, const filesystem::DependencyStatus& status,
                              bool observed_simple, bool stable = false) {
            if (pointer_slots.empty()) pointer_slots.resize(256);
            PointerEntry& entry = pointer_slots[pointer_slot_index(key.data(), key.size())];
            entry.data = key.data();
            entry.size = static_cast<std::uint32_t>(key.size());
            entry.occupied = true;
            entry.observed_simple = observed_simple;
            entry.stable = stable;
            if (!stable) entry.key.assign(key);
            else entry.key.clear();
            entry.status = status;
        }
        const filesystem::DependencyStatus* pointer_alias(std::string_view key, bool stable = false) const {
            if (pointer_slots.empty()) return nullptr;
            const PointerEntry& entry = pointer_slots[pointer_slot_index(key.data(), key.size())];
            if (!entry.occupied || !entry.observed_simple || entry.data != key.data() ||
                entry.size != key.size()) return nullptr;
            if (stable && entry.stable) return &entry.status;
            if (entry.stable) return nullptr;
            if (!entry.key.empty() && entry.key == key) return &entry.status;
            return nullptr;
        }
        const filesystem::DependencyStatus* find_or_remember(std::string_view key, std::uint64_t& h, bool& should_cache,
                                                             bool stable = false) {
            if (!pointer_slots.empty()) {
                const PointerEntry& entry = pointer_slots[pointer_slot_index(key.data(), key.size())];
                if (entry.occupied && entry.data == key.data() && entry.size == key.size() &&
                    ((stable && entry.stable) || entry.key == key)) {
                    h = 0;
                    should_cache = false;
                    return &entry.status;
                }
            }
            h = hash_key(key);
            if (!slots.empty()) {
                std::size_t pos = static_cast<std::size_t>(h) & (slots.size() - 1);
                while (slots[pos].occupied) {
                    if (slots[pos].hash == h && slots[pos].key == key) return &slots[pos].status;
                    pos = (pos + 1) & (slots.size() - 1);
                }
            }
            if (seen.empty()) seen.assign(65536, 0);
            const std::size_t pos = static_cast<std::size_t>(h ^ (h >> 32)) & (seen.size() - 1);
            if (seen[pos] == h) { should_cache = true; return nullptr; }
            seen[pos] = h;
            should_cache = false;
            return nullptr;
        }
        void emplace_hashed(std::string_view key, const filesystem::DependencyStatus& status, std::uint64_t h,
                            bool observed_simple = false, bool stable = false) {
            if (count >= 8192) return;
            if (slots.empty() || (count + 1) * 10 >= slots.size() * 7) {
                std::vector<Entry> next(std::max<std::size_t>(16, slots.empty() ? 16 : slots.size() * 2));
                for (auto& entry : slots) if (entry.occupied) {
                    std::size_t pos = static_cast<std::size_t>(entry.hash) & (next.size() - 1);
                    while (next[pos].occupied) pos = (pos + 1) & (next.size() - 1);
                    next[pos] = std::move(entry);
                }
                slots = std::move(next);
            }
            std::size_t pos = static_cast<std::size_t>(h) & (slots.size() - 1);
            while (slots[pos].occupied) {
                if (slots[pos].hash == h && slots[pos].key == key) {
                    slots[pos].status = status;
                    remember_pointer(key, status, observed_simple, stable);
                    return;
                }
                pos = (pos + 1) & (slots.size() - 1);
            }
            slots[pos].occupied = true; slots[pos].hash = h; slots[pos].key.assign(key); slots[pos].status = status; ++count;
            remember_pointer(key, status, observed_simple, stable);
        }
        void clear() { slots.clear(); pointer_slots.clear(); count = 0; seen.clear(); last_content_parent.clear(); last_content_parent_valid = false; last_content_skip = false; last_output_parent.clear(); last_output_parent_valid = false; last_output_checked = false; }
    };
    std::vector<std::string> build_reasons(const TrackedInfo& info, DependencyStatusCache* cache = nullptr,
                                           bool record_hybrid_refresh = false) const;
    std::vector<std::string> build_reasons_json(const TrackedInfo& info, DependencyStatusCache* cache,
                                                bool record_hybrid_refresh = false) const;
    bool needs_build(const TrackedInfo& info, std::string* reason = nullptr) const;
    bool build_one(TrackedInfo& info, std::optional<BuildError>* out_error = nullptr, std::vector<std::string>* identities = nullptr);
    int build_all(bool force, bool explain = false, bool repair = false);
    int build_names(const std::vector<std::string>& names, bool force, bool explain = false);
    // True while the project was opened by the lightweight targeted path and
    // only the requested tracked entries are materialised. Any operation that
    // needs the complete tracking model materialises it on demand.
    bool partial_tracked() const { return partial_tracked_; }
    bool ensure_full_tracked_loaded() const;
    // Look up a tracked entry without forcing full materialisation in targeted
    // partial mode. Pointers are stable for the lifetime of the ProjectInfo.
    const TrackedInfo* lookup_tracked_no_materialize(const std::string& name) const;

    // Build-mode hint for v4.4 build hooks. The CLI sets "auto" for the watch
    // loop; other modes are derived from the build entry point itself.
    std::string build_mode_hint_ = "updated";
    // Effective hook mode for the current build invocation (file hooks read it
    // inside build_many).
    std::string current_hook_mode_ = "updated";

    // Page names built by the most recent build_all/build_names/build_many
    // call, exposed to the structured automation API.
    std::vector<std::string> last_build_affected;

    // Central epoch-completion rule (CP3.1, D-020): every controlled exit
    // after ownership acquisition routes through this and returns the command
    // exit code. The marker records uncertainty, not failure: it is cleared on
    // success AND on an ordinary failure (failed pages carry a failure record,
    // succeeded pages committed normally), and kept only when a mutation could
    // not be brought back to a consistent state (unresolved_mutation()). A
    // repair additionally needs every page settled (rebuilt or carrying a
    // failure record) and its required sweep to converge.
    int finish_if_epoch_complete(ProjectOwnership& ownership, int result, bool repair);
    // Body of build_all once ownership is held (also the automatic recovery
    // path: a stale marker runs it with force+repair).
    int build_all_owned(ProjectOwnership& ownership, bool force, bool explain, bool repair);

    // CP4 repair sweep: called after a successful repair rebuild. Removes only
    // derived artifacts Nift can establish as its own: pagination surplus of
    // currently-paginated tracked pages (REQUIRED, failures propagate) and
    // orphan .info.json metadata (REQUIRED); stale stored hashes are
    // best-effort cache hygiene. Historical public outputs of removed pages are
    // PRESERVED (their paths are only knowable from distrustable derived
    // metadata - documented limitation). Returns false if a required sweep
    // operation fails (repair must not certify convergence).
    bool repair_derived_state();

    // CP2.2 monotonic flag set BEFORE any recovery-relevant derived mutation
    // (output write, script run, reconcile deletion). Since D-020 it no longer
    // decides the marker by itself: a failed page is settled per page
    // (settle_failed_page), and only a reconcile failure after deletions turns
    // it into an unresolved mutation.
    void mark_mutation() { mutation_started_.store(true, std::memory_order_relaxed); }
    bool mutation_started() const { return mutation_started_.load(std::memory_order_relaxed); }
    // D-020: set when a derived-state mutation could not be brought back to a
    // consistent state (a Nift-owned write failed, a failure record or output
    // restore could not be written, reconcile failed after removing files).
    // Only this keeps .nift/.unfinished after a controlled exit.
    void mark_unresolved() { unresolved_mutation_.store(true, std::memory_order_relaxed); }
    bool unresolved_mutation() const { return unresolved_mutation_.load(std::memory_order_relaxed); }

    bool reconcile_watch();
    WatchList& watch_list();

private:
    static std::string project_fingerprint_of(const json::Document& model);
    void write_project_fingerprint(const std::string& fingerprint) const;
    void invalidate_project_value() const;
    void invalidate_content_model() const;
    void invalidate_hierarchy() const;

    std::unique_ptr<niftid::Catalogue> identity_catalogue_;
    bool identity_reload_pending_ = false;
    void reload_identity_catalogue();
    bool metadata_path_is_safe_prepared(unsigned id) const;
    WatchList* watch_ = nullptr;
    mutable std::mutex project_value_mutex_;
    mutable std::shared_ptr<const nift::RuntimeValue> runtime_project_value_;
    mutable std::string project_fingerprint_;
    mutable std::mutex content_model_mutex_;
    mutable std::shared_ptr<const content_model::Model> content_model_value_;
    mutable std::mutex hierarchy_mutex_;
    mutable std::shared_ptr<const HierarchyIndex> hierarchy_;
    void apply_hybrid_refresh_overlay(const std::string& name, const filesystem::DependencyStatus& status,
                                      json::Document& document) const;
    void queue_hybrid_refresh(const std::string& name, const filesystem::DependencyStatus& status,
                              const json::Document& document, DependencyStatusCache* cache,
                              const std::map<std::string, std::string>* verified_hybrid_stamps = nullptr) const;
    void ensure_hybrid_refresh_overlay_loaded_locked() const;
    void flush_hybrid_refresh_overlay() const;
    mutable std::mutex hybrid_refresh_mutex_;
    mutable bool hybrid_refresh_loaded_ = false;
    mutable bool hybrid_refresh_corrupt_ = false;
    mutable std::uint32_t hybrid_overlay_version_ = 0;
    mutable std::vector<std::string> hybrid_stamp_table_;
    mutable std::unordered_map<std::string, std::uint32_t> hybrid_stamp_ids_;
    mutable std::unordered_map<std::string, HybridRefreshRecord> hybrid_refresh_records_;
    mutable std::vector<std::pair<std::string, HybridRefreshRecord>> hybrid_refresh_pending_;
    mutable std::mutex pending_sidecar_cache_mutex_;
    mutable std::string pending_sidecar_cache_;
    mutable std::vector<project_read::TrackingMutation> pending_tracking_mutations_;
    void flush_pending_sidecar_cache();
    filesystem::DependencyStatus cached_dependency_status(std::string_view relative_path, DependencyStatusCache* cache,
                                                          bool stable_key = false) const;
    bool observed_path_exists(std::string_view path, DependencyStatusCache* cache, bool stable_key = false) const;
    std::atomic<bool> mutation_started_{false};
    std::atomic<bool> unresolved_mutation_{false};
    // True once build_many processed every job (each one succeeded, failed
    // with a failure record, or was blocked with one); repair needs it.
    bool last_build_settled_ = false;
    struct PageAttempt;
    bool build_one_attempt(TrackedInfo& info, std::optional<BuildError>* out_error, std::vector<std::string>* identities, PageAttempt& attempt);
    // Leaves a failed page consistent and dirty: restores last-good outputs
    // of scripted pages, writes the failure record, marks unresolved on error.
    void settle_failed_page(const TrackedInfo& info, const PageAttempt& attempt);
    // D-020 failed-page list (.nift/failed.json): names of tracked pages whose
    // last build failed (or was blocked by a failed prerequisite). Their
    // page-info and last-good outputs are left untouched; the list only makes
    // them dirty
    // ("previous build of this page failed") whatever selected them. Absent
    // when empty, so a healthy project pays one stat per command.
    std::unordered_set<std::string> failed_pages_;
    std::unordered_set<std::string> pending_pages_;
    bool failed_pages_dirty_ = false;
    std::mutex failed_mutex_;
    std::unordered_set<std::string> failed_now_;
    std::filesystem::path failed_pages_path() const;
    void load_failed_pages();
    // Merges this build's outcome into the failed/pending lists on disk and
    // rewrites them. pending_pages_ names pages whose build was interrupted
    // before they completed; they are rebuilt by the next build just like
    // failed pages, while preserving pending global work across targeted runs.
    bool save_failed_pages(const std::unordered_set<std::string>& succeeded,
                           const std::unordered_set<std::string>& failed,
                           const std::unordered_set<std::string>& pending = {});
public:
    // feature-host-deps (D-006 decision): the tracked page that owns `path` as
    // a build output (its output file or one of its pagination outputs), or
    // nullopt. `path` must already be canonical (std::filesystem::
    // weakly_canonical); owner outputs are canonicalised the same way, so a
    // symlinked output directory or an alternative spelling still matches.
    std::optional<std::string> output_owner(const std::filesystem::path& canonical_path) const;
    // Drops untracked names (and removes the list when it becomes empty);
    // run on every build and by untrack/rm/mv. False on a write failure.
    bool prune_failed_pages();
private:
    // Large-project compact page state: fixed-size records plus shared string
    // tables and dependency-id lists, avoiding both random .info.json reads and
    // retaining every page's full JSON in memory. Threshold-gated so small
    // projects and all existing small-scale contracts keep the direct per-file
    // path; corrupt/missing/mismatched entries always fall back to the
    // authoritative info file. Mutations append compact records from build
    // workers; full successful rebuilds replace the database atomically.
    struct CompactCache;
    mutable std::mutex info_pack_mutex_;
    mutable std::shared_ptr<CompactCache> compact_cache_;
    mutable bool info_pack_checked_ = false;
    // Large modified-mode projects may store page metadata only in the
    // consolidated page-cache database. The marker/header bit makes that mode
    // explicit so damaged/missing metadata always falls back to a rebuild.
    bool authoritative_metadata_ = false;
    mutable bool compact_delta_clean_ = true;
    bool fresh_metadata_ = false;
    bool converted_authoritative_ = false;
    bool content_root_absent_ = false;
    std::string content_root_prefix_;
    std::string content_root_relative_;
    std::string fs_root_boundary_;
    bool lightweight_tracking_ = false;
    mutable std::mutex pack_shards_mutex_;
    mutable std::vector<std::string> pack_shard_paths_;
    // Directory-mtime snapshots for generated output and content parents.
    // When a parent directory's mtime still matches the snapshot taken after a
    // successful build, every tracked output in it still exists and no
    // per-page .deps.json sidecar was added/removed. A mismatch falls back to
    // the authoritative per-file checks and refreshes the snapshot after a
    // successful full build. Only large modified-mode projects use it.
    mutable std::unordered_map<std::string, std::pair<std::int64_t, std::uint32_t>> dir_snapshot_;
    mutable bool dir_snapshot_loaded_ = false;
    mutable std::atomic<bool> dir_snapshot_mismatch_{false};
    mutable std::mutex dir_snapshot_mismatch_mutex_;
    mutable std::unordered_set<std::string> dir_snapshot_mismatch_parents_;
    void record_dir_snapshot_mismatch(const std::string& parent) const;
    mutable std::mutex output_listing_mutex_;
    mutable std::unordered_map<std::string, std::shared_ptr<const std::unordered_set<std::string>>> output_dir_listings_;
    void ensure_dir_snapshot_loaded() const;
    void refresh_dir_snapshot(bool refresh_all, const std::vector<std::string>& extra_dirs = {});
    bool content_parent_skip_user_dependencies(std::string_view parent, DependencyStatusCache* cache) const;
    bool output_parent_checked(std::string_view parent, DependencyStatusCache* cache) const;
    void collect_dir_parents(const TrackedInfo& info, std::unordered_set<std::string>& dirs) const;
    void ensure_info_pack_loaded(bool load_delta = true) const;
    void reset_info_pack() const;
    bool write_authoritative_fast_sidecar() const;
    bool info_pack_enabled() const;
    bool merge_pack_shards(bool replace_all, bool allow_missing_placeholders = false, bool skip_delta_compaction = false);
    bool fold_authoritative_delta();
    void release_pack_record_range(std::size_t first, std::size_t count) const;
    void invalidate_tracked_indexes() const;
    mutable std::unordered_map<std::string, std::size_t> tracked_index_;
    mutable std::unordered_set<std::string> tracked_output_index_;
    mutable bool tracked_output_index_valid_ = false;
    mutable std::mutex tracked_output_index_mutex_;
    struct PaginatedOwner { std::string directory, prefix, extension, name; };
    mutable std::unordered_map<std::string, std::string> output_owner_index_;
    mutable std::vector<PaginatedOwner> paginated_owner_index_;
    mutable bool output_owner_index_valid_ = false;
    mutable std::atomic<std::size_t> tracked_index_size_{static_cast<std::size_t>(-1)};
    mutable std::mutex tracked_index_mutex_;
    std::string fast_content_dir_;
    std::string fast_output_dir_;
    mutable std::mutex hash_mutex_;
    mutable std::unordered_map<std::string, std::uint64_t> current_hash_cache_;
    std::unordered_set<std::string> refreshed_hashes_;
    mutable std::mutex source_cache_mutex_;
    mutable std::unordered_map<const std::string*,std::uint64_t> observed_source_hashes_;
    mutable std::unordered_map<const std::string*,filesystem::DependencyStatus> observed_source_statuses_;
    mutable std::unordered_map<std::string, std::unique_ptr<const std::string>> shared_source_cache_;
    std::vector<std::unique_ptr<const std::string>> retired_sources_;
    mutable std::mutex json_cache_mutex_;
    mutable std::unordered_map<std::string, std::shared_ptr<const json::Document>> shared_json_cache_;
    mutable std::unordered_map<std::string, std::shared_ptr<const nift::RuntimeValue>> shared_runtime_json_cache_;
    mutable std::mutex metadata_path_mutex_;
    mutable std::unordered_map<std::string, bool> metadata_parent_safety_cache_;
    bool hybrid_stats_enabled_ = false;
    mutable std::atomic<std::uint64_t> hybrid_hash_files_{0};
    mutable std::atomic<std::uint64_t> hybrid_hash_bytes_{0};
    mutable std::atomic<std::uint64_t> hybrid_metadata_refreshes_{0};
    mutable std::atomic<std::uint64_t> hybrid_metadata_bytes_{0};
    void print_hybrid_stats() const;
    std::mutex build_output_mutex_;

    struct BuildJob {
        TrackedInfo* info = nullptr;
        std::vector<std::string> reasons;
        bool validation_only = false;
    };

    void rebuild_tracked_index() const;
    void rebuild_tracked_index_locked() const;
    void ensure_tracked_index() const;
    bool is_tracked_output(const std::filesystem::path& path) const;
    struct SidecarObservation;
    bool compact_record_eligible(const TrackedInfo& info,
                                 const std::set<std::string>& dependencies,
                                 const std::set<std::string>& reqs,
                                 const SidecarObservation* observation,
                                 const ReadObservations* observed,
                                 const PageSiteRecord* site) const;
    bool append_pack_record(const TrackedInfo& info, const std::string& bytes,
                            const std::set<std::string>& dependencies, const std::set<std::string>& reqs,
                            const std::string& content_rel, const std::string& output_rel,
                            bool effective_minify, const SidecarObservation* observation,
                            const ReadObservations* observed, const PageSiteRecord* site,
                            const filesystem::DependencyStatus* mtime_status = nullptr) const;
    bool open_impl(const std::vector<std::string>* target_names);
    std::atomic<bool> partial_tracked_{false};
    std::size_t total_tracked_count_ = 0;
    bool authoritative_fast_loaded_ = false;
    mutable std::recursive_mutex materialize_mutex_;
    std::vector<std::unique_ptr<std::vector<TrackedInfo>>> retired_tracked_storage_;
    mutable std::mutex lazy_lookup_mutex_;
    mutable std::unordered_map<std::string, std::optional<TrackedInfo>> lazy_lookup_cache_;
    void load_pack_delta_entries() const;
    bool packed_metadata_header_for_targets(std::size_t& tracked_count, bool& authoritative) const;
    bool packed_metadata_header_identity(std::size_t& tracked_count, bool& authoritative,
                                         std::uint64_t& header_hash, std::uint64_t& payload_hash,
                                         std::uint64_t& append_size) const;
    bool activate_authoritative_metadata(bool cleanup_required);
    bool finalize_authoritative_metadata();
    void retire_authoritative_metadata_if_disabled();
    std::optional<std::vector<std::string>> authoritative_page_reasons(
        const TrackedInfo& info, const std::string& content_rel, const std::string& output_rel,
        DependencyStatusCache* cache, bool output_missing_checked = false) const;
    void remove_obsolete_info_files();
    bool cached_user_dependencies_match(const TrackedInfo& info, const json::Document& document) const;
    bool load_user_dependencies(const TrackedInfo& info, std::set<std::string>& dependencies, BuildError* error = nullptr, SidecarObservation* observation = nullptr) const;
    bool dependency_changed(const std::filesystem::path& dependency, const filesystem::DependencyStatus& status,
                            const filesystem::DependencyStatus& info_status, const json::Document& document,
                            const std::string& name, bool* hybrid_metadata_refresh = nullptr,
                            std::map<std::string, std::string>* verified_hybrid_stamps = nullptr) const;
    bool refresh_hybrid_metadata(const std::filesystem::path& page_info_path,
                                 const std::map<std::string, std::string>* verified_hybrid_stamps = nullptr) const;
    // Inputs are lexically normalized within one consumer dirty-check.
    bool metadata_path_is_safe(const std::filesystem::path& normalized, const std::filesystem::path& normalized_root) const;
    std::uint64_t current_hash_cached(const std::filesystem::path& dependency) const;
    void reset_build_caches();
    void invalidate_output_caches(const std::filesystem::path& path);
    void refresh_hash_once(const std::filesystem::path& dependency,
                           const std::uint64_t* known_hash = nullptr);
    bool write_page_info(const TrackedInfo& info, const std::set<std::string>& dependencies, const std::set<std::string>& reqs, std::size_t pagination_pages, const std::map<std::string,std::string>& snapshots, const SidecarObservation* observation = nullptr,
                         const ReadObservations* observed = nullptr,
                         const struct PageSiteRecord* site = nullptr,
                         const std::map<std::string, filesystem::DependencyStatus>* observed_status = nullptr) const;
    // feature-site-dx (review R1): warnings recorded in page metadata for
    // pages that were not rebuilt, collected by build_reasons().
    mutable std::mutex outstanding_warning_mutex_;
    mutable std::map<std::string, std::vector<std::string>> outstanding_warnings_;
public:
    // Outstanding warnings of pages as recorded at their last build,
    // filtered by the current no-warn settings; filled by build_reasons().
    std::map<std::string, std::vector<std::string>> outstanding_warnings() const;
    void print_outstanding_warning_summary(const std::set<std::string>& rebuilt) const;
private:
    void append_read_observations(std::string& output, const ReadObservations& observed) const;
    void read_observation_reasons(const json::Document& document, std::vector<std::string>& reasons, DependencyStatusCache* cache = nullptr) const;
    mutable std::mutex listing_cache_mutex_;
    mutable std::unordered_map<std::string, std::string> listing_cache_;
    void print_build_error(const BuildError& error) const;
    // feature-site-dx: template build warnings, buffered per page and printed
    // after the progress line (like build errors), in job order.
    mutable std::mutex site_warning_mutex_;
    std::map<std::string, std::vector<BuildWarning>> site_warnings_by_page_;
    void print_build_warning(const BuildWarning& warning) const;
    void report_build_error(const BuildError& error, std::optional<BuildError>* out_error) const;
    int build_many(const std::vector<BuildJob>& initial_jobs, bool targeted, bool full_detail, std::size_t requested_count,
                   bool record_unfinished_pending = false, bool defer_delta_compaction = false);
};
