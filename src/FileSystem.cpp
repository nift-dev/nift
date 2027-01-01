#include "FileSystem.h"
#include "rt/thread_owned.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <array>
#include <cerrno>
#include <fstream>
#include <limits>
#include <mutex>
#include <cstring>
#include <sstream>
#include <thread>
#include <sys/stat.h>
#include <unordered_map>
#include <vector>
#ifndef _WIN32
#include <dirent.h>
#include <sys/resource.h>
#endif
#ifdef _WIN32
#include <windows.h>
#else
#include <fcntl.h>
#include <signal.h>
#include <unistd.h>
#endif

namespace fs = std::filesystem;
namespace filesystem {
#ifdef NIFT_TEST_FILESYSTEM_FAULTS
namespace {
std::atomic<unsigned long long> test_write_chunk_limit{0};
std::atomic<long long> test_write_fail_after{-1};
std::atomic<int> test_write_errno{0};
std::atomic<long long> test_close_fail_after{-1};
std::atomic<int> test_close_errno{0};
std::atomic<long long> test_open_fail_after{-1};
std::atomic<long long> test_write_eintr_after{-1};
std::atomic<int> test_open_errno{0};
}
void test_filesystem_reset_faults() {
    test_write_chunk_limit.store(0, std::memory_order_relaxed);
    test_write_fail_after.store(-1, std::memory_order_relaxed);
    test_write_errno.store(0, std::memory_order_relaxed);
    test_close_fail_after.store(-1, std::memory_order_relaxed);
    test_close_errno.store(0, std::memory_order_relaxed);
    test_open_fail_after.store(-1, std::memory_order_relaxed);
    test_open_errno.store(0, std::memory_order_relaxed);
    test_write_eintr_after.store(-1, std::memory_order_relaxed);
}
void test_filesystem_interrupt_write_once() { test_write_eintr_after.store(1, std::memory_order_relaxed); }
void test_filesystem_set_write_chunk_limit(std::size_t limit) {
    test_write_chunk_limit.store(limit, std::memory_order_relaxed);
}
void test_filesystem_fail_write_after(long long calls, int error_number) {
    test_write_fail_after.store(calls, std::memory_order_relaxed);
    test_write_errno.store(error_number, std::memory_order_relaxed);
}
void test_filesystem_fail_close_after(long long calls, int error_number) {
    test_close_fail_after.store(calls, std::memory_order_relaxed);
    test_close_errno.store(error_number, std::memory_order_relaxed);
}
void test_filesystem_fail_open_after(long long calls, int error_number) {
    test_open_fail_after.store(calls, std::memory_order_relaxed);
    test_open_errno.store(error_number, std::memory_order_relaxed);
}
#endif
#ifndef _WIN32
namespace {
std::mutex build_root_mutex;
std::string build_root_path;
std::atomic<std::uint64_t> build_root_generation{1};
struct ThreadRootBase {
    std::uint64_t generation = 0;
    int fd = -1;
    std::string root;
    ~ThreadRootBase() { if (fd >= 0) ::close(fd); }
};
ThreadRootBase& thread_root_base() { return nift::tls::owned<ThreadRootBase>(); }
int nift_open_absolute_directory(const char* path);
bool resolve_build_root(const char* path, int& root_fd, const char*& tail) {
    if (!path || !*path) return false;
    ThreadRootBase& base = thread_root_base();
    const std::uint64_t generation = build_root_generation.load(std::memory_order_acquire);
    if (base.generation != generation) {
        std::string root;
        {
            std::lock_guard<std::mutex> lock(build_root_mutex);
            root = build_root_path;
        }
        if (base.fd >= 0) { ::close(base.fd); base.fd = -1; }
        base.root = std::move(root);
        base.generation = generation;
        if (!base.root.empty()) {
            const int fd = nift_open_absolute_directory(base.root.c_str());
            base.fd = fd;
        }
    }
    if (base.fd < 0 || base.root.empty()) return false;
    const std::size_t n = base.root.size();
    if (path[0] != '/' || std::strncmp(path, base.root.c_str(), n) != 0 ||
        path[n] != '/' || path[n + 1] == '\0') return false;
    root_fd = base.fd;
    tail = path + n + 1;
    return true;
}
int nift_open_absolute_directory(const char* path) {
    int fd;
    do fd = ::open(path, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    while (fd < 0 && errno == EINTR);
    return fd;
}
int nift_open_path(const char* path, int flags, mode_t mode = 0) {
    int root_fd; const char* tail;
    if (resolve_build_root(path, root_fd, tail)) {
        int fd;
        do fd = ::openat(root_fd, tail, flags, mode); while (fd < 0 && errno == EINTR);
        return fd;
    }
    int fd;
    do fd = ::open(path, flags, mode); while (fd < 0 && errno == EINTR);
    return fd;
}
int nift_stat_path(const char* path, struct stat& info) {
    int root_fd; const char* tail;
    if (resolve_build_root(path, root_fd, tail)) {
        int rc;
        do rc = ::fstatat(root_fd, tail, &info, 0); while (rc != 0 && errno == EINTR);
        return rc;
    }
    int rc;
    do rc = ::stat(path, &info); while (rc != 0 && errno == EINTR);
    return rc;
}
}
void clear_thread_dir_fd_cache() {
    {
        std::lock_guard<std::mutex> lock(build_root_mutex);
        build_root_path.clear();
    }
    build_root_generation.fetch_add(1, std::memory_order_release);
    ThreadRootBase& base = thread_root_base();
    if (base.fd >= 0) { ::close(base.fd); base.fd = -1; }
    base.root.clear();
    base.generation = 0;
}
void set_build_root(const fs::path& root) {
    std::string value = root.native();
    while (value.size() > 1 && value.back() == '/') value.pop_back();
    {
        std::lock_guard<std::mutex> lock(build_root_mutex);
        build_root_path = std::move(value);
    }
    build_root_generation.fetch_add(1, std::memory_order_release);
}
#else
void clear_thread_dir_fd_cache() {}
void set_build_root(const fs::path&) {}
namespace {
int nift_open_path(const char* path, int flags, mode_t mode = 0) {
    int fd;
    do fd = ::open(path, flags, mode); while (fd < 0 && errno == EINTR);
    return fd;
}
int nift_stat_path(const char* path, struct stat& info) {
    int rc;
    do rc = ::stat(path, &info); while (rc != 0 && errno == EINTR);
    return rc;
}
}
#endif

std::string read_file(const fs::path& path) {
    return read_file_checked(path).value_or(std::string());
}

std::optional<std::string> read_file_checked_native(const fs::path::value_type* path) {
#ifdef _WIN32
    return read_file_checked(fs::path(path));
#else
    const int fd = nift_open_path(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK | O_NOCTTY);
    if (fd < 0) return std::nullopt;
    struct CloseFile { int fd; ~CloseFile() { ::close(fd); } } close_file{fd};
    struct stat status{};
    int inspected;
    do inspected = ::fstat(fd, &status);
    while (inspected < 0 && errno == EINTR);
    std::string contents;
    if (inspected < 0 || !S_ISREG(status.st_mode) || status.st_size < 0 ||
        static_cast<std::uintmax_t>(status.st_size) > contents.max_size()) return std::nullopt;
    contents.resize(static_cast<std::size_t>(status.st_size));
    for (std::size_t offset = 0; offset < contents.size();) {
        const auto count = std::min(contents.size() - offset,
                                    static_cast<std::size_t>(std::numeric_limits<ssize_t>::max()));
        const ssize_t got = ::read(fd, contents.data() + offset, count);
        if (got < 0 && errno == EINTR) continue;
        if (got <= 0) return std::nullopt;
        offset += static_cast<std::size_t>(got);
    }
    return contents;
#endif
}

std::optional<std::string> read_file_checked(const fs::path& path) {
#ifdef _WIN32
    std::error_code type_error;
    if (!fs::is_regular_file(path, type_error)) return std::nullopt;
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) return std::nullopt;
    const std::streamoff size = file.tellg();
    if (size < 0) return std::nullopt;
    if (size == 0) return std::string();
    std::string contents(static_cast<std::size_t>(size), '\0');
    file.seekg(0);
    file.read(contents.data(), size);
    if (!file && !file.eof()) return std::nullopt;
    return contents;
#else
    // Keep file identity and size tied to the same descriptor. Besides avoiding
    // a path stat plus ifstream setup per metadata/content read, this prevents
    // a file replacement between type check and open from producing an empty
    // or unrelated read under parallel renders.
    const int fd = nift_open_path(path.c_str(), O_RDONLY | O_CLOEXEC | O_NONBLOCK | O_NOCTTY);
    if (fd < 0) return std::nullopt;
    struct CloseFile {
        int fd;
        ~CloseFile() { ::close(fd); }
    } close_file{fd};

    struct stat status{};
    int inspected;
    do inspected = ::fstat(fd, &status);
    while (inspected < 0 && errno == EINTR);
    std::string contents;
    if (inspected < 0 || !S_ISREG(status.st_mode) || status.st_size < 0 ||
        static_cast<std::uintmax_t>(status.st_size) > contents.max_size()) return std::nullopt;
    contents.resize(static_cast<std::size_t>(status.st_size));
    for (std::size_t offset = 0; offset < contents.size();) {
        const auto count = std::min(contents.size() - offset,
                                    static_cast<std::size_t>(std::numeric_limits<ssize_t>::max()));
        const ssize_t got = ::read(fd, contents.data() + offset, count);
        if (got < 0 && errno == EINTR) continue;
        if (got <= 0) return std::nullopt;
        offset += static_cast<std::size_t>(got);
    }
    return contents;
#endif
}

static bool ensure_parent_directory_created(const fs::path& path) {
    const fs::path parent = path.parent_path();
    if (parent.empty()) return false;

#ifndef _WIN32
    // Build workers tend to alternate between a very small number of output and
    // metadata directories. A tiny path cache avoids allocating/normalising a
    // string and hashing it for every generated file.
    // B03: no TLS destructor registration (rt/thread_owned.h).
    struct Recent { std::array<fs::path, 4> parents; std::size_t count = 0; };
    Recent& recent = nift::tls::owned<Recent>();
    auto& recent_parents = recent.parents;
    std::size_t& recent_count = recent.count;
    for (std::size_t i = 0; i < recent_count; ++i)
        if (recent_parents[i] == parent) return false;
#endif

    // Windows workers can fault when the CRT destroys the cached paths at
    // thread exit. Check/create the parent directly, with no owned TLS path.
    std::error_code error;
    bool created = false;
#ifdef _WIN32
    created = fs::create_directories(parent, error);
#else
    if (::mkdir(parent.c_str(), 0777) == 0) {
        created = true;
    } else if (errno == EEXIST) {
        created = false;
    } else if (errno == ENOENT) {
        created = fs::create_directories(parent, error);
    } else {
        error = std::error_code(errno, std::generic_category());
    }
#endif
#ifndef _WIN32
    if (!error) {
        if (recent_count < recent_parents.size()) recent_parents[recent_count++] = parent;
        else {
            for (std::size_t i = 1; i < recent_parents.size(); ++i) recent_parents[i - 1] = std::move(recent_parents[i]);
            recent_parents.back() = parent;
        }
    }
#endif
    return created && !error;
}

static void ensure_parent_directory(const fs::path& path) {
    (void)ensure_parent_directory_created(path);
}

static bool temporary_owner_pid(std::string_view name, unsigned long long& pid) {
    constexpr std::string_view marker = ".nift-tmp-";
    const std::size_t marker_pos = name.rfind(marker);
    if (marker_pos == std::string::npos) return false;
    const std::size_t pid_begin = marker_pos + 10;
    const std::size_t pid_end = name.find('-', pid_begin);
    if (pid_end == std::string::npos || pid_end == pid_begin) return false;

    unsigned long long value = 0;
    for (std::size_t i = pid_begin; i < pid_end; ++i) {
        const unsigned char ch = static_cast<unsigned char>(name[i]);
        if (ch < '0' || ch > '9') return false;
        const unsigned digit = static_cast<unsigned>(ch - '0');
        if (value > (std::numeric_limits<unsigned long long>::max() - digit) / 10) return false;
        value = value * 10 + digit;
    }
    pid = value;
    return true;
}

static bool process_is_alive(unsigned long long pid) {
    if (pid == 0) return false;
#ifdef _WIN32
    if (pid > static_cast<unsigned long long>(std::numeric_limits<DWORD>::max())) return false;
    HANDLE process = ::OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, static_cast<DWORD>(pid));
    if (!process) return ::GetLastError() == ERROR_ACCESS_DENIED;
    DWORD exit_code = 0;
    const bool alive = ::GetExitCodeProcess(process, &exit_code) && exit_code == STILL_ACTIVE;
    ::CloseHandle(process);
    return alive;
#else
    if (pid > static_cast<unsigned long long>(std::numeric_limits<pid_t>::max())) return false;
    errno = 0;
    if (::kill(static_cast<pid_t>(pid), 0) == 0) return true;
    return errno == EPERM;
#endif
}

// Remove crash-leftover .nift-tmp-* files in `parent` using raw directory
// enumeration (no per-entry fs::path allocation). The caller holds the
// recovery mutex and the once-per-epoch-per-parent decision is already made.
static void scan_parent_for_stale_temporaries(const fs::path& parent) {
#ifdef _WIN32
    std::wstring pattern = parent.native();
    if (pattern.empty()) pattern = L".";
    if (pattern.back() != L'\\' && pattern.back() != L'/') pattern += L'\\';
    pattern += L'*';
    WIN32_FIND_DATAW find_data;
    HANDLE h_find = ::FindFirstFileW(pattern.c_str(), &find_data);
    if (h_find == INVALID_HANDLE_VALUE) return;
    do {
        const std::wstring wide_name(find_data.cFileName);
        std::string name;
        name.reserve(wide_name.size());
        for (const wchar_t w : wide_name) name.push_back(static_cast<char>(w));
        unsigned long long owner_pid = 0;
        if (!temporary_owner_pid(name, owner_pid) || process_is_alive(owner_pid)) continue;
        std::error_code ignored;
        fs::remove(parent / wide_name, ignored);
    } while (::FindNextFileW(h_find, &find_data));
    ::FindClose(h_find);
#else
    DIR* dir = ::opendir(parent.c_str());
    if (!dir) return;
    while (const dirent* entry = ::readdir(dir)) {
        const char* name = entry->d_name;
        unsigned long long owner_pid = 0;
        if (!temporary_owner_pid(name, owner_pid) || process_is_alive(owner_pid)) continue;
        std::error_code ignored;
        fs::remove(parent / name, ignored);
    }
    ::closedir(dir);
#endif
}

namespace {
std::atomic<std::uint64_t> recovery_epoch{0};
std::mutex recovery_mutex;
std::unordered_map<std::string, std::uint64_t> recovered_parent_epochs;
#ifdef NIFT_TEST_RECOVERY_STATS
std::atomic<std::uint64_t> recovery_scan_count{0};
#endif
}

void begin_recovery_epoch() {
    // Build passes are the recovery lifetime boundary. The expensive directory
    // sweep remains lazy (first write to each parent), but a later build pass in
    // the same long-running process gets another opportunity to recover a temp
    // left after the previous pass had already scanned that parent.
    recovery_epoch.fetch_add(1, std::memory_order_relaxed);
#ifndef _WIN32
    // Refresh path-relative build-root descriptors at the same lifetime
    // boundary so a project root replaced between passes is reopened.
    build_root_generation.fetch_add(1, std::memory_order_release);
#endif
}

// Native path string/view aliases: std::filesystem::path stores wchar_t on
// Windows and char on POSIX, so the recovery hot path must not assume the
// native() representation is narrow.
using native_path_string = std::basic_string<fs::path::value_type>;
using native_path_view = std::basic_string_view<fs::path::value_type>;

static std::string native_to_narrow(const native_path_view& view) {
#if defined(_WIN32)
    return fs::path(view).string();
#else
    return std::string(view);
#endif
}

static void remove_stale_temporaries(const fs::path& path) {
    // Recovery once ran before every generated-file write, making a flat N-page
    // build O(N^2). Each parent is now scanned at most once per recovery epoch.
    // An epoch begins before each build pass; short-lived non-build commands use
    // their process-lifetime epoch. Temp names carry their owner PID so an
    // overlapping live Nift process is preserved conservatively.
    const std::uint64_t epoch = recovery_epoch.load(std::memory_order_relaxed);

    // Cheap parent identity: the byte span before the last native separator,
    // taken from the path's internal string (no fs::path allocation). This is
    // the hot repeated-write path (flat N-page tree), so it must avoid any
    // allocation; the full parent path is only materialized on a miss.
    static constexpr fs::path::value_type k_separators[] = {
        static_cast<fs::path::value_type>('/'), static_cast<fs::path::value_type>('\\'),
        fs::path::value_type(0)};
    const native_path_string& native = path.native();
    const std::size_t sep = native.find_last_of(k_separators);
    // A path with no parent separator has parent "." (empty view).
    const native_path_view parent_view =
        sep == std::string::npos ? native_path_view() : native_path_view(native).substr(0, sep);

    // Windows archive testing found heap corruption at the destructor of
    // the worker-local recovery cache. Use the existing shared epoch map
    // on Windows to avoid that TLS cleanup path.
#ifndef _WIN32
    // Micro-cache avoids path normalization, hashing and locking on the hot
    // repeated-write path. The epoch is part of the key so persistent threads
    // cannot accidentally turn once-per-build recovery back into once-per-process.
    struct RecentParent { native_path_string parent; std::uint64_t epoch = 0; };
    // B03: no TLS destructor registration (rt/thread_owned.h).
    struct RecentCache { std::array<RecentParent, 4> parents; std::size_t count = 0; };
    RecentCache& recent_cache = nift::tls::owned<RecentCache>();
    auto& recent_parents = recent_cache.parents;
    std::size_t& recent_count = recent_cache.count;
    for (std::size_t i = 0; i < recent_count; ++i)
        if (recent_parents[i].epoch == epoch && native_path_view(recent_parents[i].parent) == parent_view)
            return;
#endif

    const fs::path parent = sep == std::string::npos ? fs::path(".") : fs::path(parent_view);
    // Build-derived paths are already absolute and normalized, so the parent
    // string is directly usable as the recovery key; only fall back to
    // absolute/normalize for non-absolute paths. Scanning an already-scanned
    // equivalent spelling is harmless (removal is idempotent).
    std::string key;
    if (path.is_absolute()) {
        key = native_to_narrow(parent_view);
    } else {
        std::error_code key_error;
        key = fs::absolute(parent, key_error).lexically_normal().string();
    }

    {
        std::lock_guard<std::mutex> lock(recovery_mutex);
        const auto found = recovered_parent_epochs.find(key);
        if (found == recovered_parent_epochs.end() || found->second != epoch) {
#ifdef NIFT_TEST_RECOVERY_STATS
            recovery_scan_count.fetch_add(1, std::memory_order_relaxed);
#endif
            // Enumerate raw directory names without per-entry fs::path
            // allocations: on a flat N-thousand-file output tree the previous
            // directory_iterator loop (path+filename+string per entry)
            // dominated the recovery cost. Temp names are ASCII, so the
            // narrow-name check is lossless for matching purposes.
            scan_parent_for_stale_temporaries(parent);
            recovered_parent_epochs[key] = epoch;
        }
    }

#ifndef _WIN32
    RecentParent recent{native_path_string(parent_view), epoch};
    if (recent_count < recent_parents.size()) recent_parents[recent_count++] = std::move(recent);
    else {
        for (std::size_t i = 1; i < recent_parents.size(); ++i) recent_parents[i - 1] = std::move(recent_parents[i]);
        recent_parents.back() = std::move(recent);
    }
#endif
}

#ifdef NIFT_TEST_RECOVERY_STATS
std::uint64_t recovery_scan_count_for_tests() {
    return recovery_scan_count.load(std::memory_order_relaxed);
}

void reset_recovery_scan_count_for_tests() {
    recovery_scan_count.store(0, std::memory_order_relaxed);
}
#endif

static fs::path temporary_sibling(const fs::path& path) {
    static std::atomic<unsigned long long> counter{0};
#ifdef _WIN32
    const auto pid = static_cast<unsigned long long>(::GetCurrentProcessId());
#else
    const auto pid = static_cast<unsigned long long>(::getpid());
#endif
    const auto id = counter.fetch_add(1, std::memory_order_relaxed);
    fs::path temp = path;
    temp += ".nift-tmp-" + std::to_string(pid) + "-" + std::to_string(id);
    return temp;
}

bool replace_file_atomic(const fs::path& temp, const fs::path& path) {
#ifdef _WIN32
    std::error_code status_error;
    const bool existed = fs::exists(path, status_error) && !status_error;
    const fs::perms original_permissions = existed ? fs::status(path, status_error).permissions() : fs::perms::unknown;
    if (existed && !status_error) {
        std::error_code permission_error;
        fs::permissions(path, fs::perms::owner_read | fs::perms::owner_write |
                               fs::perms::group_read | fs::perms::others_read,
                        fs::perm_options::replace, permission_error);
    }
    if (::MoveFileExW(temp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) return true;
    if (existed && original_permissions != fs::perms::unknown) {
        std::error_code ignored;
        fs::permissions(path, original_permissions, fs::perm_options::replace, ignored);
    }
    std::error_code cleanup;
    fs::remove(temp, cleanup);
    return false;
#else
    // Writes resolve destination paths directly. Cached directory descriptors
    // are reserved for high-volume read/stat lookups; bypassing them here
    // preserves stale-directory correctness without a per-write identity stat.
    std::error_code error;
    fs::rename(temp, path, error);
    if (!error) return true;
    fs::remove(temp, error);
    return false;
#endif
}

static bool write_temp_file(const fs::path& temp, const std::string& contents) {
#ifndef _WIN32
    int fd;
#ifdef NIFT_TEST_FILESYSTEM_FAULTS
    const long long fail_open = test_open_fail_after.load();
    if (fail_open >= 0) {
        if (fail_open == 0) { errno = test_open_errno.load(); return false; }
        test_open_fail_after.fetch_sub(1);
    }
#endif
    auto open_temp = [&]() {
        int opened;
        do opened = nift_open_path(temp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0666);
        while (opened < 0 && errno == EINTR);
        return opened;
    };
    fd = open_temp();
    if (fd < 0 && (errno == ENOENT || errno == ENOTDIR)) {
        std::error_code parent_ec;
        fs::create_directories(temp.parent_path(), parent_ec);
        if (!parent_ec || fs::is_directory(temp.parent_path(), parent_ec)) fd = open_temp();
    }
#ifdef NIFT_TEST_FILESYSTEM_FAULTS
    if (fd < 0 && test_open_fail_after.load() == -1 && test_open_errno.load() != 0)
        errno = test_open_errno.load();
#endif
    if (fd < 0) return false;
    std::size_t offset = 0;
    while (offset < contents.size()) {
        std::size_t wanted = contents.size() - offset;
#ifdef NIFT_TEST_FILESYSTEM_FAULTS
        const long long fail_after = test_write_fail_after.load();
        if (fail_after >= 0) {
            if (fail_after == 0) { ::close(fd); errno = test_write_errno.load(); return false; }
            test_write_fail_after.fetch_sub(1);
        }
        const unsigned long long chunk = test_write_chunk_limit.load();
        if (chunk > 0 && wanted > chunk) wanted = static_cast<std::size_t>(chunk);
        const long long eintr_after = test_write_eintr_after.load();
        if (eintr_after >= 0) {
            if (eintr_after == 0) { test_write_eintr_after.store(-1); errno = EINTR; continue; }
            test_write_eintr_after.fetch_sub(1);
        }
#endif
        const ssize_t n = ::write(fd, contents.data() + offset, wanted);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) { ::close(fd); return false; }
        offset += static_cast<std::size_t>(n);
    }
    bool close_ok = true;
#ifdef NIFT_TEST_FILESYSTEM_FAULTS
    const long long fail_close = test_close_fail_after.load();
    if (fail_close >= 0) {
        if (fail_close == 0) { ::close(fd); errno = test_close_errno.load(); return false; }
        test_close_fail_after.fetch_sub(1);
    }
#endif
    if (::close(fd) != 0) close_ok = false;
    return close_ok;
#else
    std::ofstream file(temp, std::ios::binary | std::ios::trunc);
    if (!file) return false;
    file.write(contents.data(), static_cast<std::streamsize>(contents.size()));
    file.close();
    return bool(file);
#endif
}
static bool file_contents_equal(const fs::path& path, const std::string& contents,
                                bool* readonly_out = nullptr) {
#ifndef _WIN32
    const int fd = [&]() {
        int opened;
        do opened = nift_open_path(path.c_str(), O_RDONLY | O_CLOEXEC | O_NONBLOCK | O_NOCTTY);
        while (opened < 0 && errno == EINTR);
        return opened;
    }();
    if (fd < 0) return false;
    struct CloseFile { int fd; ~CloseFile() { ::close(fd); } } close_file{fd};
    struct stat info{};
    if (::fstat(fd, &info) != 0 || !S_ISREG(info.st_mode)) return false;
    if (info.st_size < 0 || static_cast<std::uintmax_t>(info.st_size) != contents.size()) return false;
    if (readonly_out) *readonly_out = (info.st_mode & S_IWUSR) == 0;
    if (contents.empty()) return true;
    constexpr std::size_t chunk_size = 65536;
    std::array<char, chunk_size> buffer{};
    std::size_t offset = 0;
    while (offset < contents.size()) {
        const std::size_t wanted = std::min(chunk_size, contents.size() - offset);
        ssize_t n;
        do n = ::read(fd, buffer.data(), wanted);
        while (n < 0 && errno == EINTR);
        if (n <= 0) return false;
        const std::size_t got = static_cast<std::size_t>(n);
        if (std::memcmp(buffer.data(), contents.data() + offset, got) != 0) return false;
        offset += got;
    }
    char extra = 0;
    ssize_t extra_read;
    do extra_read = ::read(fd, &extra, 1);
    while (extra_read < 0 && errno == EINTR);
    return extra_read == 0;
#else
    std::error_code error;
    if (!fs::is_regular_file(path, error) || error) return false;
    const auto size = fs::file_size(path, error);
    if (error || size != contents.size()) return false;
    if (readonly_out) {
        const auto permissions = fs::status(path, error).permissions();
        *readonly_out = !error && (permissions & fs::perms::owner_write) == fs::perms::none;
    }
    if (contents.empty()) return true;
    std::ifstream file(path, std::ios::binary);
    if (!file) return false;
    constexpr std::size_t chunk_size = 8192;
    std::array<char, chunk_size> buffer{};
    std::size_t offset = 0;
    while (offset < contents.size()) {
        const std::size_t wanted = std::min(chunk_size, contents.size() - offset);
        file.read(buffer.data(), static_cast<std::streamsize>(wanted));
        if (file.gcount() != static_cast<std::streamsize>(wanted)) return false;
        if (!std::equal(buffer.data(), buffer.data() + wanted, contents.data() + offset)) return false;
        offset += wanted;
    }
    return true;
#endif
}
// Stamp "now" using the same clock the filesystem uses for ordinary writes.
// A user-space clock (std::chrono) can run up to one kernel tick ahead of the
// coarse clock that stamps file modifications, so a source edited just after a
// build would otherwise look older than the build metadata and be missed by
// modified-mode incremental builds (Runtime 2.0 CP01).
static bool refresh_modified_time_now_impl(const fs::path& path) {
#ifndef _WIN32
    int rc;
    do rc = ::utimensat(AT_FDCWD, path.c_str(), nullptr, 0);
    while (rc != 0 && errno == EINTR);
    return rc == 0;
#else
    // NTFS stamps ordinary writes from the coarse system clock
    // (GetSystemTimeAsFileTime, ~15.6 ms ticks); file_clock::now() uses the
    // precise clock and can run ahead of later writes. Stamp from the same
    // coarse clock. (Not compiled in the Linux-only campaign environment;
    // verification pending Windows CI, decision D-004.)
    HANDLE handle = CreateFileW(path.c_str(), FILE_WRITE_ATTRIBUTES,
                                FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (handle == INVALID_HANDLE_VALUE) return false;
    FILETIME now;
    GetSystemTimeAsFileTime(&now);
    const BOOL ok = SetFileTime(handle, nullptr, nullptr, &now);
    CloseHandle(handle);
    return ok != 0;
#endif
}
bool refresh_modified_time_now(const fs::path& path) {
    return refresh_modified_time_now_impl(path);
}

bool write_file(const fs::path& path, const std::string& contents) {
    ensure_parent_directory(path);
    remove_stale_temporaries(path);
    const fs::path temp = temporary_sibling(path);
    if (!write_temp_file(temp, contents)) {
        std::error_code cleanup;
        fs::remove(temp, cleanup);
        return false;
    }
    return replace_file_atomic(temp, path);
}


std::filesystem::perms file_permissions(const fs::path& path) {
    std::error_code error;
    return fs::status(path, error).permissions();
}

static bool apply_mode(const fs::path& path, fs::perms mode) {
#ifdef _WIN32
    std::error_code error;
    fs::permissions(path, mode, fs::perm_options::replace, error);
    return !error;
#else
    const auto bits = static_cast<unsigned>(mode & fs::perms::all);
    int rc;
    do rc = ::chmod(path.c_str(), static_cast<mode_t>(bits));
    while (rc != 0 && errno == EINTR);
    return rc == 0;
#endif
}

bool write_readonly_file(const fs::path& path, const std::string& contents, fs::perms mode, bool recover_stale_temporaries) {
    ensure_parent_directory(path);
    if (recover_stale_temporaries) remove_stale_temporaries(path);
    // A forced full build still renders and validates every page, but replacing
    // byte-identical files would pay an unnecessary temp-write + rename cost.
    // Refreshing the mtime preserves the build-current marker used by modified
    // mode while avoiding filesystem churn. Any content change still takes the
    // transactional path below and therefore retains last-good interruption
    // safety. If touching is unsupported, fall back to the transactional write.
    bool readonly = false;
    if (file_contents_equal(path, contents, &readonly)) {
        if ((readonly || apply_mode(path, mode)) && refresh_modified_time_now_impl(path)) return true;
    }
    const fs::path temp = temporary_sibling(path);
    if (!write_temp_file(temp, contents)) {
        std::error_code cleanup;
        fs::remove(temp, cleanup);
        return false;
    }
    if (!apply_mode(temp, mode)) {
        std::error_code cleanup;
        fs::remove(temp, cleanup);
        return false;
    }
    return replace_file_atomic(temp, path);
}

bool write_readonly_files(const std::vector<std::pair<fs::path, std::string>>& files, fs::perms mode, bool recover_stale_temporaries) {
    if (files.empty()) return true;
    struct Staged { fs::path path; fs::path temp; fs::path backup; bool had_original = false; bool committed = false; };
    std::vector<Staged> staged;
    staged.reserve(files.size());

    auto cleanup = [&] {
        for (auto& item : staged) {
            std::error_code ignored;
            if (!item.temp.empty()) fs::remove(item.temp, ignored);
            ignored.clear();
            if (!item.backup.empty()) fs::remove(item.backup, ignored);
        }
    };

    // Stage every new file before replacing any existing output. This makes
    // write/permission failures all-or-none across a pagination set.
    for (const auto& [path, contents] : files) {
        ensure_parent_directory(path);
        if (recover_stale_temporaries) remove_stale_temporaries(path);
        Staged item;
        item.path = path;
        item.temp = temporary_sibling(path);
        if (!write_temp_file(item.temp, contents) || !apply_mode(item.temp, mode)) {
            staged.push_back(std::move(item));
            cleanup();
            return false;
        }
        std::error_code error;
        item.had_original = fs::exists(path, error) && !error;
        if (item.had_original) {
            item.backup = temporary_sibling(path);
            fs::copy_file(path, item.backup, fs::copy_options::overwrite_existing, error);
            if (error) { staged.push_back(std::move(item)); cleanup(); return false; }
        }
        staged.push_back(std::move(item));
    }

    for (std::size_t i = 0; i < staged.size(); ++i) {
        if (!replace_file_atomic(staged[i].temp, staged[i].path)) {
            // Best-effort rollback of outputs already replaced in this group.
            for (std::size_t j = 0; j < i; ++j) {
                if (!staged[j].committed) continue;
                if (staged[j].had_original) {
                    replace_file_atomic(staged[j].backup, staged[j].path);
                    staged[j].backup.clear();
                } else {
                    remove_owned_file(staged[j].path);
                }
            }
            cleanup();
            return false;
        }
        staged[i].temp.clear();
        staged[i].committed = true;
    }
    cleanup();
    return true;
}
// CP3 direct in-place write. In-place truncation of an existing read-only
// output fails on POSIX, so make it writable first (the historical direct-write
// retry). A crash mid-write can leave a truncated file; that is the documented
// risk recovered by the .unfinished marker + repair protocol (run
// automatically by the next build, D-020).
bool write_direct_file(const fs::path& path, const std::string& contents, fs::perms mode, bool recover_stale_temporaries) {
    const bool parent_created = ensure_parent_directory_created(path);
    if (parent_created) recover_stale_temporaries = false;
    // Direct writes do not create temps, but crash-leftover .nift-tmp-* files
    // (from authoritative/atomic writes or older builds) must still be
    // recovered by a relevant build pass. The epoch cache makes this a single
    // directory scan per parent per build pass (never the historical O(N^2)).
    // Targeted builds suppress the scan: a targeted write into a flat
    // million-file output directory must not enumerate the whole directory;
    // interrupted builds are recovered by the full repair epoch instead.
    if (recover_stale_temporaries) remove_stale_temporaries(path);
#ifndef _WIN32
    const auto open_for_write = [&](fs::perms creation_mode) {
        const mode_t bits = static_cast<mode_t>(creation_mode & fs::perms::all);
        int fd;
        do fd = nift_open_path(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, bits);
        while (fd < 0 && errno == EINTR);
        return fd;
    };
    int fd = open_for_write(mode == fs::perms::unknown
        ? (fs::perms::owner_read | fs::perms::owner_write | fs::perms::group_read | fs::perms::others_read)
        : mode);
    if (fd < 0 && (errno == ENOENT || errno == ENOTDIR)) {
        std::error_code parent_ec;
        fs::create_directories(path.parent_path(), parent_ec);
        if (!parent_ec || fs::is_directory(path.parent_path(), parent_ec))
            fd = open_for_write(mode == fs::perms::unknown
                ? (fs::perms::owner_read | fs::perms::owner_write | fs::perms::group_read | fs::perms::others_read)
                : mode);
    }
    if (fd < 0 && (errno == EACCES || errno == EROFS)) {
        const fs::perms writable = fs::perms::owner_read | fs::perms::owner_write |
                                   fs::perms::group_read | fs::perms::others_read;
        if (!apply_mode(path, writable)) return false;
        fd = open_for_write(writable);
    }
    if (fd >= 0) {
        struct CloseFd { int fd; ~CloseFd() { if (fd >= 0) ::close(fd); } } guard{fd};
        std::size_t offset = 0;
        while (offset < contents.size()) {
            std::size_t wanted = contents.size() - offset;
#ifdef NIFT_TEST_FILESYSTEM_FAULTS
            const long long fail_after = test_write_fail_after.load();
            if (fail_after >= 0) {
                if (fail_after == 0) { errno = test_write_errno.load(); return false; }
                test_write_fail_after.fetch_sub(1);
            }
            const unsigned long long chunk = test_write_chunk_limit.load();
            if (chunk > 0 && wanted > chunk) wanted = static_cast<std::size_t>(chunk);
            const long long eintr_after = test_write_eintr_after.load();
            if (eintr_after >= 0) {
                if (eintr_after == 0) { test_write_eintr_after.store(-1); errno = EINTR; continue; }
                test_write_eintr_after.fetch_sub(1);
            }
#endif
            const ssize_t written = ::write(fd, contents.data() + offset, wanted);
            if (written < 0 && errno == EINTR) continue;
            if (written <= 0) return false;
            offset += static_cast<std::size_t>(written);
        }
        const auto target_bits = static_cast<unsigned>(mode & fs::perms::all);
        if (mode != fs::perms::unknown) {
            int chmod_rc;
            do chmod_rc = ::fchmod(fd, static_cast<mode_t>(target_bits));
            while (chmod_rc != 0 && errno == EINTR);
            if (chmod_rc != 0) return false;
        }
#ifdef NIFT_TEST_FILESYSTEM_FAULTS
        const long long fail_close = test_close_fail_after.load();
        if (fail_close >= 0) {
            if (fail_close == 0) { errno = test_close_errno.load(); return false; }
            test_close_fail_after.fetch_sub(1);
        }
#endif
        const int close_rc = ::close(fd);
        guard.fd = -1;
        if (close_rc != 0) return false;
        return true;
    }
#endif
    auto write_now = [&]() {
        std::ofstream file(path, std::ios::binary | std::ios::trunc);
        if (!file) return false;
        file.write(contents.data(), static_cast<std::streamsize>(contents.size()));
        return bool(file);
    };
    if (!write_now()) {
        const fs::perms writable = fs::perms::owner_read | fs::perms::owner_write |
                                   fs::perms::group_read | fs::perms::others_read;
        if (!apply_mode(path, writable) || !write_now()) return false;
    }
    return apply_mode(path, mode);
}

bool write_direct_files(const std::vector<std::pair<fs::path, std::string>>& files, fs::perms mode, bool recover_stale_temporaries) {
    for (const auto& [path, contents] : files)
        if (!write_direct_file(path, contents, mode, recover_stale_temporaries)) return false;
    return true;
}

std::optional<fs::path> backup_file(const fs::path& path) {
    const fs::path backup = temporary_sibling(path);
    std::error_code error;
    fs::copy_file(path, backup, fs::copy_options::overwrite_existing, error);
    if (error) {
        std::error_code ignored;
        fs::remove(backup, ignored);
        return std::nullopt;
    }
    return backup;
}

bool remove_owned_file(const fs::path& path) {
    std::error_code error;
    const bool exists = fs::exists(path, error);
    if (error) return false;
    if (!exists) return true;

    // Generated output and metadata are deliberately read-only. POSIX permits
    // unlinking them from a writable directory, but Windows requires clearing
    // the read-only attribute before removal.
    fs::permissions(path, fs::perms::owner_write, fs::perm_options::add, error);
    if (error) return false;
    error.clear();
    return fs::remove(path, error) && !error;
}

bool path_exists_native(const fs::path::value_type* path) {
#ifdef _WIN32
    std::error_code error;
    return fs::exists(fs::path(path), error);
#else
    struct stat info {};
    return nift_stat_path(path, info) == 0;
#endif
}

bool path_exists(const fs::path& path) {
#ifdef _WIN32
    std::error_code error;
    return fs::exists(path, error);
#else
    struct stat info {};
    return nift_stat_path(path.c_str(), info) == 0;
#endif
}

bool file_readable(const fs::path& path) {
    std::error_code error;
    if (!fs::is_regular_file(path, error)) return false;
    std::ifstream file(path, std::ios::binary);
    return bool(file);
}

bool file_exists(const fs::path& path) {
#ifdef _WIN32
    std::error_code error;
    return fs::is_regular_file(path, error);
#else
    struct stat info {};
    return nift_stat_path(path.c_str(), info) == 0 && S_ISREG(info.st_mode);
#endif
}

std::string normalise_slashes(std::string path) {
    std::replace(path.begin(), path.end(), '\\', '/');
    return path;
}

bool has_parent_component(std::string path) {
    path = normalise_slashes(path);
    std::stringstream stream(path);
    std::string component;
    while (std::getline(stream, component, '/')) if (component == "..") return true;
    return false;
}

bool valid_extension(const std::string& extension) {
    return !extension.empty() && extension.front() == '.' &&
           extension.find('/') == std::string::npos &&
           extension.find('\\') == std::string::npos;
}

bool valid_package_name(const std::string& name) {
    if (name.empty() || name.size() > 64) return false;
    auto ascii_alnum = [](unsigned char c) {
        return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9');
    };
    if (!ascii_alnum(static_cast<unsigned char>(name.front())) ||
        !ascii_alnum(static_cast<unsigned char>(name.back()))) return false;
    for (unsigned char c : name)
        if (!ascii_alnum(c) && c != '-' && c != '_') return false;

    if (name == "con" || name == "prn" || name == "aux" || name == "nul") return false;
    if (name.size() == 4 && (name.rfind("com", 0) == 0 || name.rfind("lpt", 0) == 0) &&
        name[3] >= '1' && name[3] <= '9') return false;
    return true;
}

#ifdef _WIN32
static bool windows_resolved_path(const fs::path& path, fs::path& resolved) {
    fs::path existing = path;
    fs::path suffix;
    while (!existing.empty()) {
        HANDLE handle = CreateFileW(existing.c_str(), 0,
                                    FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                    nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
        if (handle != INVALID_HANDLE_VALUE) {
            const DWORD flags = FILE_NAME_NORMALIZED | VOLUME_NAME_DOS;
            const DWORD required = GetFinalPathNameByHandleW(handle, nullptr, 0, flags);
            if (required == 0) { CloseHandle(handle); return false; }
            std::vector<wchar_t> buffer(static_cast<std::size_t>(required) + 1);
            const DWORD length = GetFinalPathNameByHandleW(handle, buffer.data(),
                                                            static_cast<DWORD>(buffer.size()), flags);
            CloseHandle(handle);
            if (length == 0 || length >= buffer.size()) return false;

            std::wstring final_path(buffer.data(), length);
            if (final_path.rfind(L"\\\\?\\UNC\\", 0) == 0)
                final_path = L"\\\\" + final_path.substr(8);
            else if (final_path.rfind(L"\\\\?\\", 0) == 0)
                final_path.erase(0, 4);
            resolved = (fs::path(std::move(final_path)) / suffix).lexically_normal();
            return true;
        }

        const DWORD open_error = GetLastError();
        if (open_error != ERROR_FILE_NOT_FOUND && open_error != ERROR_PATH_NOT_FOUND) return false;

        // A dangling reparse point also reports a missing target when followed.
        // Do not mistake it for a genuinely absent path component.
        handle = CreateFileW(existing.c_str(), 0,
                             FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                             nullptr, OPEN_EXISTING,
                             FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
        if (handle != INVALID_HANDLE_VALUE) { CloseHandle(handle); return false; }
        const DWORD reparse_error = GetLastError();
        if (reparse_error != ERROR_FILE_NOT_FOUND && reparse_error != ERROR_PATH_NOT_FOUND) return false;

        const fs::path parent = existing.parent_path();
        if (parent.empty() || parent == existing) return false;
        suffix = existing.filename() / suffix;
        existing = parent;
    }
    return false;
}
#endif

std::optional<fs::path> resolved_path(const fs::path& path) {
    std::error_code error;
    const fs::path absolute = fs::absolute(path, error).lexically_normal();
    if (error) return std::nullopt;
#ifdef _WIN32
    fs::path resolved;
    if (!windows_resolved_path(absolute, resolved)) return std::nullopt;
    return resolved;
#else
    const fs::path resolved = fs::weakly_canonical(absolute, error);
    if (error) return std::nullopt;
    return resolved;
#endif
}

bool path_within(const fs::path& base, const fs::path& candidate) {
    const fs::path normalized_base = fs::absolute(base).lexically_normal();
    const fs::path normalized_candidate = fs::absolute(candidate).lexically_normal();

#ifndef _WIN32
    // Reject obvious lexical escapes first.
    const fs::path lexical_relative = normalized_candidate.lexically_relative(normalized_base);
    if (lexical_relative.empty()) {
        if (normalized_candidate != normalized_base) return false;
    } else if (*lexical_relative.begin() == "..") {
        return false;
    }
#endif

    // Then resolve existing prefixes/symlinks. MinGW's weakly_canonical does
    // not reliably follow native reparse points, so Windows resolves through
    // handles and appends any non-existent suffix to the resolved ancestor.
    fs::path canonical_base;
    fs::path canonical_candidate;
#ifdef _WIN32
    if (!windows_resolved_path(normalized_base, canonical_base) ||
        !windows_resolved_path(normalized_candidate, canonical_candidate)) return false;
#else
    std::error_code error;
    canonical_base = fs::weakly_canonical(normalized_base, error);
    if (error) return false;
    canonical_candidate = fs::weakly_canonical(normalized_candidate, error);
    if (error) return false;
#endif

    const fs::path canonical_relative = canonical_candidate.lexically_relative(canonical_base);
    if (canonical_relative.empty()) return canonical_candidate == canonical_base;
    return *canonical_relative.begin() != "..";
}

DependencyStatus dependency_status_native(const fs::path::value_type* path) {
    DependencyStatus result;
#ifdef _WIN32
    // Omit OPEN_REPARSE_POINT: observe the target, not the symlink/junction leaf.
    // BACKUP_SEMANTICS also permits directory dependencies. Sharing mirrors stat.
    HANDLE handle = CreateFileW(path, FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
        OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (handle == INVALID_HANDLE_VALUE) {
        result.error = std::error_code(static_cast<int>(GetLastError()), std::system_category());
        return result;
    }
    FILE_BASIC_INFO info{};
    const bool ok = GetFileInformationByHandleEx(handle, FileBasicInfo, &info, sizeof(info)) != 0;
    const DWORD error = ok ? ERROR_SUCCESS : GetLastError();
    if (ok) {
        BY_HANDLE_FILE_INFORMATION identity{};
        if (GetFileInformationByHandle(handle, &identity)) {
            result.device = identity.dwVolumeSerialNumber;
            result.inode = (static_cast<std::uint64_t>(identity.nFileIndexHigh) << 32) |
                            static_cast<std::uint64_t>(identity.nFileIndexLow);
            result.size = (static_cast<std::uint64_t>(identity.nFileSizeHigh) << 32) |
                           static_cast<std::uint64_t>(identity.nFileSizeLow);
            result.is_directory = (identity.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
            result.is_regular = !result.is_directory;
        }
        const auto cticks = static_cast<std::uint64_t>(info.ChangeTime.QuadPart);
        result.ctime.seconds = static_cast<std::int64_t>(cticks / 10000000ull) - 11644473600ll;
        result.ctime.nanoseconds = static_cast<std::uint32_t>((cticks % 10000000ull) * 100ull);
    }
    CloseHandle(handle);
    if (!ok) {
        result.error = std::error_code(static_cast<int>(error), std::system_category());
        return result;
    }
    const auto ticks = static_cast<std::uint64_t>(info.LastWriteTime.QuadPart);
    result.mtime.seconds = static_cast<std::int64_t>(ticks / 10000000ull) - 11644473600ll;
    result.mtime.nanoseconds = static_cast<std::uint32_t>((ticks % 10000000ull) * 100ull);
#else
    struct stat info{};
    if (nift_stat_path(path, info) != 0) {
        result.error = std::error_code(errno, std::generic_category());
        return result;
    }
#ifdef __APPLE__
    result.mtime.seconds = info.st_mtimespec.tv_sec;
    result.mtime.nanoseconds = static_cast<std::uint32_t>(info.st_mtimespec.tv_nsec);
    result.ctime.seconds = info.st_ctimespec.tv_sec;
    result.ctime.nanoseconds = static_cast<std::uint32_t>(info.st_ctimespec.tv_nsec);
#else
    result.mtime.seconds = info.st_mtim.tv_sec;
    result.mtime.nanoseconds = static_cast<std::uint32_t>(info.st_mtim.tv_nsec);
    result.ctime.seconds = info.st_ctim.tv_sec;
    result.ctime.nanoseconds = static_cast<std::uint32_t>(info.st_ctim.tv_nsec);
#endif
    result.size = info.st_size > 0 ? static_cast<std::uint64_t>(info.st_size) : 0;
    result.device = static_cast<std::uint64_t>(info.st_dev);
    result.inode = static_cast<std::uint64_t>(info.st_ino);
    result.is_directory = S_ISDIR(info.st_mode);
    result.is_regular = S_ISREG(info.st_mode);
#endif
    result.exists = true;
    return result;
}

DependencyStatus dependency_status_native(const char* path, std::size_t length) {
#ifdef _WIN32
    return dependency_status_native(fs::path(std::string(path, length)).c_str());
#else
    DependencyStatus result;
    std::string terminated(path, length);
    struct stat info{};
    if (nift_stat_path(terminated.c_str(), info) != 0) {
        result.error = std::error_code(errno, std::generic_category());
        return result;
    }
#ifdef __APPLE__
    result.mtime.seconds = info.st_mtimespec.tv_sec;
    result.mtime.nanoseconds = static_cast<std::uint32_t>(info.st_mtimespec.tv_nsec);
    result.ctime.seconds = info.st_ctimespec.tv_sec;
    result.ctime.nanoseconds = static_cast<std::uint32_t>(info.st_ctimespec.tv_nsec);
#else
    result.mtime.seconds = info.st_mtim.tv_sec;
    result.mtime.nanoseconds = static_cast<std::uint32_t>(info.st_mtim.tv_nsec);
    result.ctime.seconds = info.st_ctim.tv_sec;
    result.ctime.nanoseconds = static_cast<std::uint32_t>(info.st_ctim.tv_nsec);
#endif
    result.size = info.st_size > 0 ? static_cast<std::uint64_t>(info.st_size) : 0;
    result.device = static_cast<std::uint64_t>(info.st_dev);
    result.inode = static_cast<std::uint64_t>(info.st_ino);
    result.is_directory = S_ISDIR(info.st_mode);
    result.is_regular = S_ISREG(info.st_mode);
    result.exists = true;
    return result;
#endif
}

DependencyStatus dependency_status(const fs::path& path) {
    return dependency_status_native(path.c_str());
}
NativeLeafState dependency_leaf_native(const fs::path::value_type* path) {
#ifdef _WIN32
    const DWORD attributes=::GetFileAttributesW(path);
    if(attributes==INVALID_FILE_ATTRIBUTES) {
        const DWORD error=::GetLastError();
        return error==ERROR_FILE_NOT_FOUND||error==ERROR_PATH_NOT_FOUND
            ? NativeLeafState::Missing : NativeLeafState::Error;
    }
    // Reparse leaves are handled by the exact existing fs::symlink_status /
    // physical containment helper; no assumption that all tags are symlinks.
    return attributes&FILE_ATTRIBUTE_REPARSE_POINT ? NativeLeafState::Reparse : NativeLeafState::Plain;
#else
    struct stat info{};
    if(::lstat(path,&info)!=0)return errno==ENOENT ? NativeLeafState::Missing : NativeLeafState::Error;
    return S_ISLNK(info.st_mode) ? NativeLeafState::Symlink : NativeLeafState::Plain;
#endif
}

bool direct_package_store(const fs::path& project) {
    // Check both components without following them. On Windows, MinGW's
    // weakly_canonical can leave native links and junctions unresolved.
    const fs::path metadata = project / ".nift";
    for (const fs::path& component : {metadata, metadata / "packages"}) {
        const auto state = dependency_leaf_native(component.c_str());
        if (state != NativeLeafState::Plain && state != NativeLeafState::Missing) return false;
    }
    return true;
}

fs::file_time_type modified_time(const fs::path& path) {
    std::error_code error;
    const auto value = fs::last_write_time(path, error);
    return error ? fs::file_time_type::min() : value;
}

std::uint64_t hash_bytes_update(std::uint64_t hash, const void* data, std::size_t size) {
    const auto* bytes = static_cast<const unsigned char*>(data);
    constexpr std::uint64_t prime = 1099511628211ull;
    while (size >= 8) {
        hash = (hash ^ bytes[0]) * prime;
        hash = (hash ^ bytes[1]) * prime;
        hash = (hash ^ bytes[2]) * prime;
        hash = (hash ^ bytes[3]) * prime;
        hash = (hash ^ bytes[4]) * prime;
        hash = (hash ^ bytes[5]) * prime;
        hash = (hash ^ bytes[6]) * prime;
        hash = (hash ^ bytes[7]) * prime;
        bytes += 8;
        size -= 8;
    }
    while (size--) hash = (hash ^ *bytes++) * prime;
    return hash;
}

std::uint64_t hash_bytes(const std::string& contents) {
    return hash_bytes_update(kHashBytesSeed, contents.data(), contents.size());
}

static std::uint64_t hash_directory(const fs::path& directory) {
    std::vector<fs::path> children;
    std::error_code error;
    for (const auto& entry : fs::directory_iterator(directory, error)) children.push_back(entry.path().filename());
    std::sort(children.begin(), children.end());

    std::uint64_t hash = 14695981039346656037ull;
    for (const auto& name : children) {
        const std::string relative_name = name.generic_string();
        hash ^= hash_bytes(relative_name);
        hash *= 1099511628211ull;
        hash ^= hash_path(directory / name);
        hash *= 1099511628211ull;
    }
    return hash;
}

std::uint64_t hash_path(const fs::path& path) {
    std::error_code error;
    if (fs::is_directory(path, error)) return hash_directory(path);
    // feature-host-deps: the same value as hash_bytes(read_file(path)) without
    // holding the file in memory (dependency files can be arbitrarily large).
    return hash_path_streamed(path);
}

std::uint64_t hash_path_streamed(const fs::path& path) {
    std::error_code error;
    const auto status = fs::status(path, error);
    if (!error && fs::is_directory(status)) return hash_path(path);
    // hash_path hashes read_file(path): the first file_size bytes of a
    // regular file, nothing for anything else (devices and FIFOs are never read).
    if (error || !fs::is_regular_file(status)) return kHashBytesSeed;
#ifndef _WIN32
    // Validate size and content through one descriptor, matching the raw-fd
    // whole-file reader and avoiding an independent path stat/ifstream race.
    int fd;
    do fd = nift_open_path(path.c_str(), O_RDONLY | O_CLOEXEC | O_NONBLOCK | O_NOCTTY);
    while (fd < 0 && errno == EINTR);
    if (fd < 0) return kHashBytesSeed;
    struct CloseFile { int fd; ~CloseFile() { ::close(fd); } } close_file{fd};
    struct stat info{};
    int inspected;
    do inspected = ::fstat(fd, &info);
    while (inspected < 0 && errno == EINTR);
    if (inspected < 0 || !S_ISREG(info.st_mode) || info.st_size < 0) return kHashBytesSeed;
    const std::uint64_t size = static_cast<std::uint64_t>(info.st_size);
    if (size == 0) return kHashBytesSeed;
    std::uint64_t hash = kHashBytesSeed;
    char chunk[64 * 1024];
    std::uint64_t remaining = size;
    while (remaining > 0) {
        const std::size_t want = static_cast<std::size_t>(std::min<std::uint64_t>(remaining, sizeof chunk));
        ssize_t got;
        do got = ::read(fd, chunk, want);
        while (got < 0 && errno == EINTR);
        if (got <= 0) return kHashBytesSeed;
        hash = hash_bytes_update(hash, chunk, static_cast<std::size_t>(got));
        remaining -= static_cast<std::uint64_t>(got);
    }
    return hash;
#else
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) return kHashBytesSeed;
    const std::streamoff size = file.tellg();
    if (size <= 0) return kHashBytesSeed;
    file.seekg(0);
    std::uint64_t hash = kHashBytesSeed;
    std::vector<char> chunk(static_cast<std::size_t>(std::min<std::uint64_t>(static_cast<std::uint64_t>(size), 64 * 1024)));
    std::uint64_t remaining = static_cast<std::uint64_t>(size);
    while (remaining > 0) {
        const std::size_t want = static_cast<std::size_t>(std::min<std::uint64_t>(remaining, chunk.size()));
        file.read(chunk.data(), static_cast<std::streamsize>(want));
        const std::streamsize got = file.gcount();
        if (got <= 0) break;
        hash = hash_bytes_update(hash, chunk.data(), static_cast<std::size_t>(got));
        remaining -= static_cast<std::uint64_t>(got);
        if (static_cast<std::size_t>(got) < want) break;
    }
    // read_file yields "" when the full read fails; keep the same value.
    if (remaining != 0) return kHashBytesSeed;
    return hash;
#endif
}

std::string read_access_error(const fs::path& path) {
#ifdef _WIN32
    HANDLE handle = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (handle == INVALID_HANDLE_VALUE) return "win:" + std::to_string(static_cast<unsigned long>(GetLastError()));
    CloseHandle(handle);
    return {};
#else
    int fd;
    do fd = nift_open_path(path.c_str(), O_RDONLY | O_NONBLOCK | O_NOCTTY | O_CLOEXEC);
    while (fd < 0 && errno == EINTR);
    if (fd < 0) return "errno:" + std::to_string(errno);
    ::close(fd);
    return {};
#endif
}

bool move_path(const fs::path& from, const fs::path& to, std::error_code& error, bool* partial) {
    error.clear();
    if (partial) *partial = false;
    fs::rename(from, to, error);
    if (!error) {
        // A renamed directory can leave a cached fd keyed by its old path.
        // Invalidate all thread-local directory caches on the next lookup.
        clear_thread_dir_fd_cache();
        return true;
    }
    if (error != std::errc::cross_device_link) return false;
    const std::error_code cross_device = error;
    std::error_code ignored;
    const auto status = fs::symlink_status(from, ignored);
    if (ignored || !fs::is_regular_file(status)) { error = cross_device; return false; }
    fs::path temporary = to;
    temporary += ".nift-tmp-" + std::to_string(static_cast<unsigned long long>(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::error_code step;
    fs::copy_file(from, temporary, fs::copy_options::overwrite_existing, step);
    if (!step) {
        const auto modified = fs::last_write_time(from, ignored);
        if (!ignored) fs::last_write_time(temporary, modified, ignored);
        fs::rename(temporary, to, step);
    }
    if (step) { fs::remove(temporary, ignored); error = step; return false; }
    // The destination is complete; a source that cannot be removed is an error
    // (the data now exists twice), reported like any failed move.
    if (!fs::remove(from, step) && step) { error = step; if (partial) *partial = true; return false; }
    error.clear();
    return true;
}

fs::path hash_file_path(const fs::path& root, const fs::path& path) {
    fs::path relative = path.lexically_normal().lexically_relative(root.lexically_normal());
    if (relative.empty()) relative = path.lexically_normal();
    return root / ".nift" / (relative.generic_string() + ".hash");
}

bool stored_hash_changed(const fs::path& root, const fs::path& path) {
    const fs::path hash_path_file = hash_file_path(root, path);
    if (!file_exists(hash_path_file)) return true;
    const std::string stored = read_file(hash_path_file);
    char* end = nullptr;
    const auto stored_hash = static_cast<std::uint64_t>(std::strtoull(stored.c_str(), &end, 10));
    if (end == stored.c_str()) return true;
    while (*end == ' ' || *end == '\t' || *end == '\r' || *end == '\n') ++end;
    if (*end != '\0') return true;
    return stored_hash != hash_path(path);
}

bool write_stored_hash(const fs::path& root, const fs::path& path, std::uint64_t hash) {
    const fs::path target = hash_file_path(root, path);
    const std::string text = std::to_string(hash) + "\n";
    if (file_exists(target)) {
        const auto existing = read_file_checked(target);
        if (existing && *existing == text) return true;
    }
    return write_file(target, text);
}

bool write_stored_hash(const fs::path& root, const fs::path& path) {
    return write_stored_hash(root, path, hash_path(path));
}

} // namespace filesystem
