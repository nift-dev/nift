#pragma once
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <system_error>
#include <vector>

namespace filesystem {
std::string read_file(const std::filesystem::path& path);

// The read as the single authority: `nullopt` when the file is missing, not a
// regular file, or unreadable; `Some("")` for a valid empty file; `Some(...)`
// otherwise. Lets callers classify one read into the typed error semantics
// without separate exists/readable/open probes (performance-regression repair).
std::optional<std::string> read_file_checked(const std::filesystem::path& path);
// Drop thread-local directory-fd shortcuts (POSIX). Project open calls this so
// an externally removed/recreated project directory cannot leave a stale fd.
void clear_thread_dir_fd_cache();
void set_build_root(const std::filesystem::path& root);
void begin_recovery_epoch();
// Set a file's modification time to "now" as the filesystem stamps writes
// (kernel clock on POSIX), so it compares consistently with ordinary edits.
bool refresh_modified_time_now(const std::filesystem::path& path);
bool write_file(const std::filesystem::path& path, const std::string& contents);
bool replace_file_atomic(const std::filesystem::path& temporary, const std::filesystem::path& destination);
bool write_readonly_file(const std::filesystem::path& path, const std::string& contents,
                         std::filesystem::perms mode = std::filesystem::perms::owner_read |
                                                         std::filesystem::perms::group_read |
                                                         std::filesystem::perms::others_read,
                         bool recover_stale_temporaries = true);
bool write_readonly_files(const std::vector<std::pair<std::filesystem::path, std::string>>& files,
                          std::filesystem::perms mode = std::filesystem::perms::owner_read |
                                                          std::filesystem::perms::group_read |
                                                          std::filesystem::perms::others_read,
                          bool recover_stale_temporaries = true);
std::filesystem::perms file_permissions(const std::filesystem::path& path);
// CP3: direct in-place write for REGENERABLE build-derived state (generated
// outputs, pagination outputs, .info.json). No compare, no temp+rename:
// interruption safety is provided by the project-level lock + .unfinished +
// repair protocol (automatic on the next build, D-020), not by atomic
// replacement.
bool write_direct_file(const std::filesystem::path& path, const std::string& contents,
                       std::filesystem::perms mode = std::filesystem::perms::owner_read |
                                                        std::filesystem::perms::group_read |
                                                        std::filesystem::perms::others_read,
                       bool recover_stale_temporaries = true);
bool write_direct_files(const std::vector<std::pair<std::filesystem::path, std::string>>& files,
                        std::filesystem::perms mode = std::filesystem::perms::owner_read |
                                                        std::filesystem::perms::group_read |
                                                        std::filesystem::perms::others_read,
                        bool recover_stale_temporaries = true);
bool remove_owned_file(const std::filesystem::path& path);
// D-020: copy an existing file to a PID-tagged temporary sibling (the same
// .nift-tmp-* namespace crash recovery already sweeps), keeping its mode, so a
// failed page can put its last-good output back with replace_file_atomic.
// Returns the backup path, or nullopt when the copy failed.
std::optional<std::filesystem::path> backup_file(const std::filesystem::path& path);
bool path_exists(const std::filesystem::path& path);
bool file_exists(const std::filesystem::path& path);
bool file_readable(const std::filesystem::path& path);
bool has_parent_component(std::string path);
bool valid_extension(const std::string& extension);
bool valid_package_name(const std::string& name);
bool direct_package_store(const std::filesystem::path& project);
// Resolve native symlinks/junctions for shared build-cache identity.
std::optional<std::filesystem::path> resolved_path(const std::filesystem::path& path);
bool path_within(const std::filesystem::path& base, const std::filesystem::path& candidate);
std::string normalise_slashes(std::string path);
std::filesystem::file_time_type modified_time(const std::filesystem::path& path);
// Native timestamps avoid a lossy/implementation-specific file_clock conversion.
// A status is an observation for one comparison, never a cached file identity.
struct DependencyTime {
    std::int64_t seconds = 0;
    std::uint32_t nanoseconds = 0;
    bool operator>=(const DependencyTime& other) const {
        return seconds > other.seconds || (seconds == other.seconds && nanoseconds >= other.nanoseconds);
    }
};
struct DependencyStatus {
    bool exists = false;
    bool is_regular = false;
    bool is_directory = false;
    DependencyTime mtime;
    std::error_code error;
    // Experimental hybrid-mode metadata. Populated from the same single
    // observation as mtime; other modes ignore these fields.
    std::uint64_t size = 0;
    DependencyTime ctime;
    std::uint64_t device = 0;
    std::uint64_t inode = 0;
};
DependencyStatus dependency_status_native(const std::filesystem::path::value_type* path);
DependencyStatus dependency_status_native(const char* path, std::size_t length);
bool path_exists_native(const std::filesystem::path::value_type* path);
std::optional<std::string> read_file_checked_native(const std::filesystem::path::value_type* path);
enum class NativeLeafState { Plain, Missing, Symlink, Reparse, Error };
NativeLeafState dependency_leaf_native(const std::filesystem::path::value_type* path);
DependencyStatus dependency_status(const std::filesystem::path& path);

std::uint64_t hash_bytes(const std::string& contents);
// Streaming form of hash_bytes (FNV-1a 64): hash_bytes(a + b) ==
// hash_bytes_update(hash_bytes_update(kHashBytesSeed, a), b).
inline constexpr std::uint64_t kHashBytesSeed = 14695981039346656037ull;
std::uint64_t hash_bytes_update(std::uint64_t hash, const void* data, std::size_t size);
std::uint64_t hash_path(const std::filesystem::path& path);
// feature-host-deps: hash_path's value without holding the file in memory
// (regular files are hashed in chunks; other kinds exactly as hash_path).
std::uint64_t hash_path_streamed(const std::filesystem::path& path);
// feature-host-deps: "" when `path` can be opened for reading right now,
// otherwise a stable token for the failure ("errno:13", "win:5"). Never
// blocks (FIFOs are probed non-blocking) and reads no data.
std::string read_access_error(const std::filesystem::path& path);
// feature-host-deps: rename(from, to); when that fails only because the two
// paths are on different filesystems (EXDEV) and `from` is a regular file,
// copy it to a temporary sibling of `to` (permissions and mtime kept), rename
// that over `to` (atomic on the destination filesystem), then remove `from`.
// Directories, symlinks and special files keep the EXDEV error.
// On failure `from` is intact unless *partial is set: the destination was
// written completely but `from` could not be removed afterwards (both exist).
bool move_path(const std::filesystem::path& from, const std::filesystem::path& to, std::error_code& error, bool* partial = nullptr);
std::filesystem::path hash_file_path(const std::filesystem::path& root, const std::filesystem::path& path);
bool stored_hash_changed(const std::filesystem::path& root, const std::filesystem::path& path);
bool write_stored_hash(const std::filesystem::path& root, const std::filesystem::path& path);
bool write_stored_hash(const std::filesystem::path& root, const std::filesystem::path& path,
                       std::uint64_t hash);
#ifdef NIFT_TEST_FILESYSTEM_FAULTS
void test_filesystem_reset_faults();
void test_filesystem_set_write_chunk_limit(std::size_t limit);
void test_filesystem_fail_write_after(long long calls, int error_number);
void test_filesystem_fail_close_after(long long calls, int error_number);
void test_filesystem_fail_open_after(long long calls, int error_number);
void test_filesystem_interrupt_write_once();
#endif
#ifdef NIFT_TEST_RECOVERY_STATS
std::uint64_t recovery_scan_count_for_tests();
void reset_recovery_scan_count_for_tests();
#endif
}
