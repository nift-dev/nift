#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC optimize("Os")
#endif
#include "TaskFiles.h"
#include "Sha256.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cctype>
#include <fstream>
#include <sstream>
#include <set>
#include <string_view>
#include <thread>
#include <mutex>
#include <unordered_map>
#include <unordered_set>
#ifndef _WIN32
#include <sys/stat.h>
#include <unistd.h>
#else
#include <process.h>
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#ifdef _WIN32
#define nift_getpid _getpid
#else
#define nift_getpid getpid
#endif

namespace fs = std::filesystem;

namespace nift::tasks {

namespace {

bool glob_char_equal(char a, char b) {
#ifdef _WIN32
    return std::tolower(static_cast<unsigned char>(a)) ==
           std::tolower(static_cast<unsigned char>(b));
#else
    return a == b;
#endif
}


bool match_segment_view(const std::string& pattern, std::string_view text) {
    std::size_t p = 0, t = 0, star = std::string::npos, mark = 0;
    while (t < text.size()) {
        if (p < pattern.size() && (pattern[p] == '?' || glob_char_equal(pattern[p], text[t]))) {
            ++p; ++t;
        } else if (p < pattern.size() && pattern[p] == '*') {
            star = p++;
            mark = t;
        } else if (star != std::string::npos) {
            p = star + 1;
            t = ++mark;
        } else {
            return false;
        }
    }
    while (p < pattern.size() && pattern[p] == '*') ++p;
    return p == pattern.size();
}

std::vector<std::string> split_segments(const std::string& path) {
    std::vector<std::string> result;
    std::size_t start = 0;
    while (start <= path.size()) {
        const std::size_t slash = path.find('/', start);
        const std::size_t end = slash == std::string::npos ? path.size() : slash;
        if (end > start) result.push_back(path.substr(start, end - start));
        if (slash == std::string::npos) break;
        start = slash + 1;
    }
    return result;
}

std::vector<std::string_view> string_views(const std::vector<std::string>& values) {
    std::vector<std::string_view> out;
    out.reserve(values.size());
    for (const auto& value : values) out.push_back(value);
    return out;
}

bool match_segments_dp(const std::vector<std::string>& pat,
                       const std::vector<std::string_view>& path,
                       std::size_t seg_end) {
    std::vector<char> next(seg_end + 1, 0);
    std::vector<char> cur(seg_end + 1, 0);
    next[seg_end] = 1;
    for (std::size_t pi = pat.size(); pi-- > 0;) {
        if (pat[pi] == "**") {
            cur[seg_end] = next[seg_end];
            for (std::size_t si = seg_end; si-- > 0;)
                cur[si] = static_cast<char>(next[si] || cur[si + 1]);
        } else {
            cur[seg_end] = 0;
            for (std::size_t si = seg_end; si-- > 0;)
                cur[si] = static_cast<char>(match_segment_view(pat[pi], path[si]) && next[si + 1]);
        }
        next.swap(cur);
    }
    return next[0] != 0;
}

bool match_segments_strings(const std::vector<std::string>& pat,
                            const std::vector<std::string>& raw_path) {
    const auto views = string_views(raw_path);
    return match_segments_dp(pat, views, views.size());
}

std::string static_prefix_of(const std::string& pattern) {
    const auto segments = split_segments(pattern);
    std::string prefix;
    for (const auto& segment : segments) {
        if (segment.find('*') != std::string::npos || segment.find('?') != std::string::npos) break;
        if (!prefix.empty()) prefix.push_back('/');
        prefix += segment;
    }
    return prefix;
}

bool match_pattern_with_ancestors(const std::string& pattern, const std::string& path) {
    const auto pat = split_segments(pattern);
    const auto raw_segments = split_segments(path);
    const auto segments = string_views(raw_segments);
    for (std::size_t end = 1; end <= segments.size(); ++end) {
        if (match_segments_dp(pat, segments, end)) return true;
    }
    return false;
}

bool valid_manifest_relative_path(const std::string& raw, std::string& normalized) {
    if (raw.empty() || raw.find('\0') != std::string::npos) return false;
    if (raw.find('*') != std::string::npos || raw.find('?') != std::string::npos) return false;
    if (!normalize_relative_pattern(raw, normalized)) return false;
    if (is_private_task_path(normalized)) return false;
    return true;
}

bool is_restore_temp_path(const fs::path& path) {
    return path.filename().string().find(".nift-task-restore-") != std::string::npos;
}

bool path_is_within(const fs::path& path, const fs::path& base) {
    if (base.empty()) return false;
    std::error_code ec;
    fs::path p = fs::absolute(path, ec);
    if (ec) p = path;
    p = p.lexically_normal();
    fs::path b = fs::absolute(base, ec);
    if (ec) b = base;
    b = b.lexically_normal();
    std::string ps = p.generic_string();
    std::string bs = b.generic_string();
#ifdef _WIN32
    auto lower = [](std::string value) {
        std::transform(value.begin(), value.end(), value.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        return value;
    };
    ps = lower(ps);
    bs = lower(bs);
#endif
    if (ps == bs) return true;
    if (bs.empty()) return false;
    if (bs.back() != '/') bs.push_back('/');
    return ps.rfind(bs, 0) == 0;
}

bool has_symlink_component(const fs::path& root, const std::string& relative,
                           const fs::path& stop_before = fs::path()) {
    const auto segments = split_segments(relative);
    fs::path current = root;
    for (std::size_t i = 0; i + 1 < segments.size(); ++i) {
        current /= segments[i];
        if (!stop_before.empty() && current == stop_before) break;
        std::error_code ec;
        const auto status = fs::symlink_status(current, ec);
        if (!ec && fs::is_symlink(status)) return true;
    }
    return false;
}

std::string input_hash_signature(const fs::path& path) {
#ifndef _WIN32
    struct stat info {};
    if (::stat(path.c_str(), &info) != 0) return {};
    if (!S_ISREG(info.st_mode)) return {};
#ifdef __APPLE__
    const auto& mtime = info.st_mtimespec;
    const auto& ctime = info.st_ctimespec;
#else
    const auto& mtime = info.st_mtim;
    const auto& ctime = info.st_ctim;
#endif
    return std::to_string(static_cast<long long>(info.st_size)) + ":" +
           std::to_string(static_cast<long long>(mtime.tv_sec)) + ":" +
           std::to_string(static_cast<long long>(mtime.tv_nsec)) + ":" +
           std::to_string(static_cast<long long>(ctime.tv_sec)) + ":" +
           std::to_string(static_cast<long long>(ctime.tv_nsec)) + ":" +
           std::to_string(static_cast<unsigned long long>(info.st_ino)) + ":" +
           std::to_string(static_cast<unsigned long long>(info.st_dev)) + ":" +
           std::to_string(static_cast<unsigned long long>(info.st_mode & 07777));
#else
    std::error_code ec;
    const auto status = fs::symlink_status(path, ec);
    if (ec || !fs::is_regular_file(status)) return {};
    const auto size = fs::file_size(path, ec);
    if (ec) return {};
    HANDLE handle = CreateFileW(path.wstring().c_str(), FILE_READ_ATTRIBUTES,
                                FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle == INVALID_HANDLE_VALUE) return {};
    FILE_BASIC_INFO basic{};
    BY_HANDLE_FILE_INFORMATION info{};
    std::string signature;
    if (GetFileInformationByHandleEx(handle, FileBasicInfo, &basic, sizeof(basic)) &&
        GetFileInformationByHandle(handle, &info)) {
        signature = std::to_string(static_cast<unsigned long long>(size)) + ":" +
                    std::to_string(basic.ChangeTime.QuadPart) + ":" +
                    std::to_string(basic.LastWriteTime.QuadPart) + ":" +
                    std::to_string(info.nFileIndexHigh) + ":" +
                    std::to_string(info.nFileIndexLow) + ":" +
                    std::to_string(static_cast<unsigned long long>(basic.FileAttributes));
    }
    CloseHandle(handle);
    return signature;
#endif
}

bool hash_file_into(const fs::path& path, std::string& sha256, std::uint64_t& size,
                    std::string& error, SharedInputHashCache* hash_cache = nullptr) {
    if (hash_cache != nullptr) {
        const std::string signature = input_hash_signature(path);
        const std::string cache_key = path.lexically_normal().generic_string();
        CachedFileHash cached;
        if (!signature.empty() && hash_cache->lookup(cache_key, signature, cached)) {
            sha256 = cached.sha256;
            size = cached.size;
            return true;
        }
        const auto result = nift::crypto::sha256_file(path);
        if (!result.ok()) {
            error = "cannot read input file " + path.generic_string();
            return false;
        }
        sha256 = nift::crypto::sha256_hex(result.digest);
        size = result.size;
        if (!signature.empty()) hash_cache->store(cache_key, signature, sha256, size);
        return true;
    }
    const auto result = nift::crypto::sha256_file(path);
    if (!result.ok()) {
        error = "cannot read input file " + path.generic_string();
        return false;
    }
    sha256 = nift::crypto::sha256_hex(result.digest);
    size = result.size;
    return true;
}

void add_input_entry(const fs::path& root, const fs::path& absolute,
                      const std::string& relative,
                      std::map<std::string, InputEntry>& entries,
                      std::string& error, bool& failed,
                      SharedInputHashCache* hash_cache = nullptr) {
    if (failed || entries.count(relative)) return;
    std::error_code ec;
    const auto link_status = fs::symlink_status(absolute, ec);
    if (ec) {
        error = "cannot inspect input " + relative;
        failed = true;
        return;
    }
    InputEntry entry;
    if (fs::is_symlink(link_status)) {
        entry.type = "symlink";
        const fs::path target = fs::read_symlink(absolute, ec);
        if (ec) {
            error = "cannot read input symlink " + relative;
            failed = true;
            return;
        }
        entry.link_target = target.generic_string();
        const auto target_status = fs::status(absolute, ec);
        if (!ec && fs::is_regular_file(target_status)) {
            entry.mode = static_cast<unsigned>(target_status.permissions() & fs::perms::all);
            if (!hash_file_into(absolute, entry.sha256, entry.size, error, hash_cache)) {
                failed = true;
                return;
            }
        }
    } else if (fs::is_directory(link_status)) {
        entry.type = "directory";
        const auto st = fs::status(absolute, ec);
        if (!ec) entry.mode = static_cast<unsigned>(st.permissions() & fs::perms::all);
    } else if (fs::is_regular_file(link_status)) {
        entry.type = "file";
        const auto st = fs::status(absolute, ec);
        if (ec) {
            error = "cannot stat input " + relative;
            failed = true;
            return;
        }
        entry.mode = static_cast<unsigned>(st.permissions() & fs::perms::all);
        if (!hash_file_into(absolute, entry.sha256, entry.size, error, hash_cache)) {
            failed = true;
            return;
        }
    } else {
        return;
    }
    (void)root;
    entries[relative] = std::move(entry);
}

bool is_private_scan_dir(const fs::path& path) {
    return is_private_task_path(path.filename().string());
}

bool collect_input_directory(const fs::path& root, const fs::path& directory,
                             const std::string& relative_prefix,
                             std::map<std::string, InputEntry>& entries,
                             std::string& error,
                             const fs::path& excluded_cache_root,
                             const std::vector<std::string>& exclusions,
                             SharedInputHashCache* hash_cache) {
    if (path_is_excluded(exclusions, relative_prefix)) return true;
    bool failed = false;
    add_input_entry(root, directory, relative_prefix, entries, error, failed, hash_cache);
    if (failed) return false;
    std::error_code ec;
    fs::recursive_directory_iterator it(directory, fs::directory_options::skip_permission_denied, ec), end;
    if (ec) {
        error = "cannot scan input directory " + relative_prefix;
        return false;
    }
    for (; !ec && it != end; it.increment(ec)) {
        const auto entry_status = it->symlink_status(ec);
        if (ec) break;
        const bool excluded = path_is_within(it->path(), excluded_cache_root);
        if (fs::is_directory(entry_status) && !fs::is_symlink(entry_status) &&
            (is_private_scan_dir(it->path()) || excluded)) {
            it.disable_recursion_pending();
            continue;
        }
        if (excluded) continue;
        std::string relative = relative_prefix;
        const auto relative_tail = it->path().lexically_relative(directory).generic_string();
        if (!relative_tail.empty()) {
            if (!relative.empty()) relative.push_back('/');
            relative += relative_tail;
        }
        if (is_restore_temp_path(it->path()) &&
            !fs::is_directory(entry_status)) continue;
        if (path_is_excluded(exclusions, relative)) {
            if (fs::is_directory(entry_status) && !fs::is_symlink(entry_status))
                it.disable_recursion_pending();
            continue;
        }
        add_input_entry(root, it->path(), relative, entries, error, failed, hash_cache);
        if (failed) break;
    }
    if (ec || failed) {
        if (error.empty()) error = "cannot scan input directory " + relative_prefix;
        return false;
    }
    return true;
}

bool collect_input_pattern(const fs::path& root, const std::string& pattern,
                           std::map<std::string, InputEntry>& entries,
                           std::string& error,
                           const fs::path& excluded_cache_root,
                           const std::vector<std::string>& exclusions,
                           SharedInputHashCache* hash_cache) {
    if (!pattern_has_wildcard(pattern) && path_is_excluded(exclusions, pattern)) return true;
    const fs::path exact = root / pattern;
    if (!pattern_has_wildcard(pattern)) {
        if (path_is_within(exact, excluded_cache_root)) {
            error = "task input lies inside the task cache directory: " + pattern;
            return false;
        }
        std::error_code ec;
        const auto link_status = fs::symlink_status(exact, ec);
        if (ec || !fs::exists(link_status)) return true;
        if (fs::is_directory(link_status) && !fs::is_symlink(link_status)) {
            return collect_input_directory(root, exact, pattern, entries, error, excluded_cache_root, exclusions, hash_cache);
        }
        bool failed = false;
        add_input_entry(root, exact, pattern, entries, error, failed, hash_cache);
        return !failed;
    }
    const std::string prefix = static_prefix_of(pattern);
    fs::path base = prefix.empty() ? root : root / prefix;
    if (path_is_within(base, excluded_cache_root)) {
        error = "task input pattern lies inside the task cache directory: " + pattern;
        return false;
    }
    std::error_code ec;
    if (!fs::exists(base, ec)) return true;
    if (!fs::is_directory(base, ec)) return true;
    fs::recursive_directory_iterator it(base, fs::directory_options::skip_permission_denied, ec), end;
    if (ec) {
        error = "cannot scan input path " + prefix;
        return false;
    }
    bool failed = false;
    const auto pat_segments = split_segments(pattern);
    for (; !ec && it != end; it.increment(ec)) {
        const auto entry_status = it->symlink_status(ec);
        if (ec) break;
        const bool excluded = path_is_within(it->path(), excluded_cache_root);
        if (fs::is_directory(entry_status) && !fs::is_symlink(entry_status) &&
            (is_private_scan_dir(it->path()) || excluded)) {
            it.disable_recursion_pending();
            continue;
        }
        if (excluded) continue;
        const std::string relative = it->path().lexically_relative(root).generic_string();
        if (path_is_excluded(exclusions, relative)) {
            if (fs::is_directory(entry_status) && !fs::is_symlink(entry_status))
                it.disable_recursion_pending();
            continue;
        }
        if (!match_segments_strings(pat_segments, split_segments(relative))) continue;
        if (is_restore_temp_path(it->path()) && !fs::is_directory(entry_status)) continue;
        add_input_entry(root, it->path(), relative, entries, error, failed, hash_cache);
        if (failed) break;
    }
    if (ec || failed) {
        if (error.empty()) error = "cannot scan input pattern " + pattern;
        return false;
    }
    return true;
}


bool output_ancestor_is_symlink(const fs::path& root, const std::string& relative) {
    return has_symlink_component(root, relative);
}

bool remove_task_owned_path(const fs::path& root, const std::string& relative,
                            bool allow_directory, std::string& error) {
    std::string normalized;
    if (!valid_manifest_relative_path(relative, normalized) || normalized != relative) {
        error = "refusing to remove unsafe task output path: " + relative;
        return false;
    }
    if (output_ancestor_is_symlink(root, relative)) {
        error = "refusing to remove task output through a symlinked directory: " + relative;
        return false;
    }
    const fs::path path = root / relative;
    std::error_code ec;
    const auto status = fs::symlink_status(path, ec);
    if (ec || !fs::exists(status)) return true;
    if (fs::is_directory(status) && !fs::is_symlink(status)) {
        if (!allow_directory) {
            error = "task output path is a directory where a file is expected: " + relative;
            return false;
        }
        fs::remove(path, ec);
        if (ec && ec != std::errc::directory_not_empty) {
            error = "cannot remove stale task output directory " + relative + ": " + ec.message();
            return false;
        }
    } else {
        fs::remove(path, ec);
        if (ec) {
            error = "cannot remove task output " + relative + ": " + ec.message();
            return false;
        }
    }
    return true;
}

bool write_staged_file(const fs::path& temp, const TaskCache& cache, const OutputEntry& entry,
                       std::uint64_t& bytes_read, std::string& error) {
    std::uint64_t read_bytes = 0;
    if (!cache.materialize_object_to_temp(entry.sha256, temp, entry.size, read_bytes, error))
        return false;
    bytes_read += read_bytes;
#ifndef _WIN32
    std::error_code ec;
    fs::permissions(temp, static_cast<fs::perms>(entry.mode & 0777), fs::perm_options::replace, ec);
#else
    std::error_code ec;
    if (entry.mode != 0 && (entry.mode & 0200) == 0)
        fs::permissions(temp, fs::perms::owner_read, fs::perm_options::replace, ec);
#endif
    return true;
}

} // namespace

std::string file_metadata_signature(const fs::path& path) {
    return input_hash_signature(path);
}

bool SharedInputHashCache::lookup(const std::string& key, const std::string& signature,
                                  CachedFileHash& value) {
    std::lock_guard<std::mutex> guard(mutex_);
    const auto found = entries_.find(key);
    if (found == entries_.end() || found->second.signature != signature) return false;
    value = found->second;
    return true;
}

void SharedInputHashCache::store(const std::string& key, const std::string& signature,
                                 const std::string& sha256, std::uint64_t size) {
    std::lock_guard<std::mutex> guard(mutex_);
    entries_[key] = CachedFileHash{signature, sha256, size};
    dirty_ = true;
    ++generation_;
}

void SharedInputHashCache::clear() {
    std::lock_guard<std::mutex> guard(mutex_);
    entries_.clear();
    dirty_ = false;
    ++generation_;
}

bool SharedInputHashCache::dirty() const {
    std::lock_guard<std::mutex> guard(mutex_);
    return dirty_;
}

std::size_t SharedInputHashCache::size() const {
    std::lock_guard<std::mutex> guard(mutex_);
    return entries_.size();
}

void SharedInputHashCache::load(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return;
    std::lock_guard<std::mutex> guard(mutex_);
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const std::size_t tab1 = line.find('\t');
        if (tab1 == std::string::npos) continue;
        const std::size_t tab2 = line.find('\t', tab1 + 1);
        if (tab2 == std::string::npos) continue;
        const std::string sha = line.substr(0, tab1);
        const std::string signature = line.substr(tab1 + 1, tab2 - tab1 - 1);
        const std::string key = line.substr(tab2 + 1);
        if (sha.size() != 64 || signature.empty() || key.empty()) continue;
        CachedFileHash entry;
        entry.signature = signature;
        entry.sha256 = sha;
        const std::size_t colon = signature.find(':');
        try {
            entry.size = colon == std::string::npos
                ? 0 : static_cast<std::uint64_t>(std::stoull(signature.substr(0, colon)));
        } catch (...) { entry.size = 0; }
        entries_[key] = std::move(entry);
    }
}

bool SharedInputHashCache::save(const fs::path& path) {
    std::map<std::string, CachedFileHash> snapshot;
    std::uint64_t generation = 0;
    {
        std::lock_guard<std::mutex> guard(mutex_);
        if (!dirty_) return true;
        snapshot = entries_;
        generation = generation_;
    }
    std::error_code ec;
    fs::create_directories(path.parent_path(), ec);
    if (ec) return false;
    static std::atomic<unsigned long long> save_counter{0};
    const fs::path temp = path.string() + ".tmp-" +
                          std::to_string(static_cast<unsigned long long>(nift_getpid())) + "-" +
                          std::to_string(save_counter.fetch_add(1));
    {
        std::ofstream out(temp, std::ios::binary | std::ios::trunc);
        if (!out) return false;
        for (const auto& item : snapshot) {
            if (item.first.find('\t') != std::string::npos ||
                item.first.find('\n') != std::string::npos ||
                item.first.find('\r') != std::string::npos) continue;
            out << item.second.sha256 << '\t' << item.second.signature << '\t'
                << item.first << '\n';
        }
        out.close();
        if (!out) { fs::remove(temp, ec); return false; }
    }
    fs::rename(temp, path, ec);
    if (ec) {
        std::error_code copy_ec;
        fs::copy_file(temp, path, fs::copy_options::overwrite_existing, copy_ec);
        fs::remove(temp, ec);
        if (copy_ec) return false;
    }
    std::lock_guard<std::mutex> guard(mutex_);
    if (generation_ == generation) dirty_ = false;
    return true;
}

bool pattern_has_wildcard(const std::string& pattern) {
    return pattern.find_first_of("*?") != std::string::npos;
}

bool match_relative_pattern(const std::string& pattern, const std::string& path) {
    const auto pat = split_segments(pattern);
    const auto raw_path = split_segments(path);
    const auto views = string_views(raw_path);
    return match_segments_dp(pat, views, views.size());
}

bool path_is_excluded(const std::vector<std::string>& patterns, const std::string& path) {
    for (const auto& pattern : patterns) {
        if (!pattern_is_exclusion(pattern)) continue;
        if (match_pattern_with_ancestors(pattern_body(pattern), path)) return true;
    }
    return false;
}

bool input_pattern_matches(const std::string& pattern, const std::string& path) {
    if (pattern_is_exclusion(pattern)) return false;
    const std::string body = pattern_body(pattern);
    if (!pattern_has_wildcard(body)) {
        if (path == body) return true;
        if (path.size() > body.size() && path.compare(0, body.size(), body) == 0 &&
            path[body.size()] == '/') return true;
    }
    return match_relative_pattern(body, path);
}

bool input_paths_for_task(const std::vector<std::string>& patterns, const std::string& path) {
    if (path_is_excluded(patterns, path)) return false;
    for (const auto& pattern : patterns)
        if (input_pattern_matches(pattern, path)) return true;
    return false;
}

namespace {


void split_path_views(std::string_view path, std::vector<std::string_view>& out) {
    out.clear();
    std::size_t start = 0;
    while (start <= path.size()) {
        const std::size_t slash = path.find('/', start);
        const std::size_t end = slash == std::string_view::npos ? path.size() : slash;
        if (end > start) out.push_back(path.substr(start, end - start));
        if (slash == std::string_view::npos) break;
        start = slash + 1;
    }
}

// Precompiles declared output patterns once per validation/restore pass so
// large manifests do not re-split patterns and paths for every entry.
struct OutputPatternPolicy {
    struct Pattern {
        bool exclusion = false;
        bool wildcard = false;
        std::string literal;
        std::vector<std::string> segments;
    };
    std::vector<Pattern> exclusions;
    std::vector<Pattern> inclusions;

    explicit OutputPatternPolicy(const std::vector<std::string>& patterns) {
        for (const auto& raw : patterns) {
            const bool exclusion = pattern_is_exclusion(raw);
            std::string body = pattern_body(raw);
            Pattern compiled;
            compiled.exclusion = exclusion;
            compiled.wildcard = pattern_has_wildcard(body);
            if (compiled.wildcard) compiled.segments = split_segments(body);
            else compiled.literal = std::move(body);
            if (exclusion) exclusions.push_back(std::move(compiled));
            else inclusions.push_back(std::move(compiled));
        }
    }

    bool allows(const std::string& path, std::vector<std::string_view>& scratch) const {
        bool split = false;
        for (const auto& pattern : exclusions) {
            if (!split) { split_path_views(path, scratch); split = true; }
            for (std::size_t end = 1; end <= scratch.size(); ++end) {
                if (match_segments_dp(pattern.segments, scratch, end)) return false;
            }
        }
        for (const auto& pattern : inclusions) {
            if (!pattern.wildcard) {
                if (path == pattern.literal) return true;
                if (path.size() > pattern.literal.size() &&
                    path.compare(0, pattern.literal.size(), pattern.literal) == 0 &&
                    path[pattern.literal.size()] == '/') return true;
            } else {
                if (!split) { split_path_views(path, scratch); split = true; }
                if (match_segments_dp(pattern.segments, scratch, scratch.size())) return true;
            }
        }
        return false;
    }
};

// Component-aware ordering maps path end below '/' below ordinary bytes, so
// an ancestor sorts before every descendant and each subtree is contiguous.
// Raw byte order is insufficient because, for example, 'a-b' sorts between
// 'a' and 'a/file' ('-' < '/'). MSD radix sorting gives deterministic linear
// work in total path length plus shared prefixes without per-comparison scans.
unsigned path_sort_byte(const std::string& path, std::size_t depth) {
    if (depth >= path.size()) return 0;
    const unsigned char c = static_cast<unsigned char>(path[depth]);
    return c == '/' ? 1u : static_cast<unsigned>(c) + 2u;
}

void radix_sort_paths(std::vector<const OutputEntry*>& entries,
                      std::vector<const OutputEntry*>& scratch) {
    struct Range { std::size_t begin; std::size_t end; std::size_t depth; };
    std::vector<Range> pending;
    pending.push_back(Range{0, entries.size(), 0});
    std::array<std::size_t, 258> count{};
    std::array<std::size_t, 258> next{};
    while (!pending.empty()) {
        const Range range = pending.back();
        pending.pop_back();
        if (range.end - range.begin < 2) continue;
        count.fill(0);
        for (std::size_t i = range.begin; i < range.end; ++i)
            ++count[path_sort_byte(entries[i]->path, range.depth)];
        std::size_t nonempty = 0;
        std::size_t only_bucket = 0;
        for (std::size_t b = 0; b < count.size(); ++b) {
            if (count[b]) { ++nonempty; only_bucket = b; }
        }
        if (nonempty == 1) {
            if (only_bucket != 0u)
                pending.push_back(Range{range.begin, range.end, range.depth + 1});
            continue;
        }
        std::size_t offset = range.begin;
        for (std::size_t b = 0; b < count.size(); ++b) {
            next[b] = offset;
            offset += count[b];
        }
        for (std::size_t i = range.begin; i < range.end; ++i) {
            const unsigned b = path_sort_byte(entries[i]->path, range.depth);
            scratch[next[b]++] = entries[i];
        }
        for (std::size_t i = range.begin; i < range.end; ++i) entries[i] = scratch[i];
        offset = range.begin;
        for (std::size_t b = 0; b < count.size(); ++b) {
            const std::size_t size = count[b];
            if (size > 1 && b != 0u)
                pending.push_back(Range{offset, offset + size, range.depth + 1});
            offset += size;
        }
    }
}

bool path_component_descendant(const std::string& child, const std::string& ancestor) {
    return child.size() > ancestor.size() &&
           child.compare(0, ancestor.size(), ancestor) == 0 &&
           child[ancestor.size()] == '/';
}

} // namespace

bool validate_and_sort_manifest_outputs(const TaskDefinition& task,
                                        const std::vector<OutputEntry>& outputs,
                                        std::string& error) {
    std::unordered_set<std::string_view> seen;
    seen.reserve(outputs.size());
    OutputPatternPolicy policy(task.outputs);
    std::vector<std::string_view> scratch;
    for (const auto& entry : outputs) {
        std::string normalized;
        if (!valid_manifest_relative_path(entry.path, normalized) || normalized != entry.path ||
            entry.path.find(".nift-task-restore-") != std::string::npos) {
            error = "cache manifest contains an unsafe output path: " + entry.path;
            return false;
        }
        if (!seen.insert(std::string_view(entry.path)).second) {
            error = "cache manifest contains duplicate output path: " + entry.path;
            return false;
        }
        if (!policy.allows(entry.path, scratch)) {
            error = "cache manifest output is outside declared task outputs: " + entry.path;
            return false;
        }
        if (entry.type == "symlink") {
            if (entry.link_target.empty() || entry.link_target.find('\0') != std::string::npos) {
                error = "cache manifest contains an invalid symlink target";
                return false;
            }
        } else if (entry.type != "directory" && entry.type != "file") {
            error = "cache manifest contains an unknown output type";
            return false;
        }
    }
    if (outputs.size() < 2) return true;
    // Component-aware sorted traversal finds every non-directory ancestor. We
    // retain the previous error precedence: the first input-order descendant
    // with an ancestor conflict, reporting its shallowest non-directory
    // ancestor, without per-prefix substring allocations, tree nodes, or a
    // per-entry conflict result array.
    std::vector<const OutputEntry*> sorted;
    sorted.reserve(outputs.size());
    for (const auto& entry : outputs) sorted.push_back(&entry);
    std::vector<const OutputEntry*> sort_scratch(outputs.size());
    radix_sort_paths(sorted, sort_scratch);
    struct StackNode { const OutputEntry* entry; const OutputEntry* first_non_directory; };
    std::vector<StackNode> stack;
    stack.reserve(16);
    const OutputEntry* best_conflict_ancestor = nullptr;
    std::size_t best_conflict_index = outputs.size();
    for (const auto* entry : sorted) {
        while (!stack.empty() &&
               !path_component_descendant(entry->path, stack.back().entry->path)) {
            stack.pop_back();
        }
        const OutputEntry* inherited = stack.empty() ? nullptr : stack.back().first_non_directory;
        if (inherited) {
            const std::size_t original_index = static_cast<std::size_t>(entry - outputs.data());
            if (original_index < best_conflict_index) {
                best_conflict_index = original_index;
                best_conflict_ancestor = inherited;
            }
        }
        const OutputEntry* first_non_dir = inherited;
        if (!first_non_dir && entry->type != "directory") first_non_dir = entry;
        stack.push_back(StackNode{entry, first_non_dir});
    }
    if (best_conflict_ancestor) {
        error = "cache manifest output path overlaps a non-directory entry: " +
                best_conflict_ancestor->path;
        return false;
    }
    return true;
}

bool output_path_allowed(const std::vector<std::string>& patterns, const std::string& path) {
    OutputPatternPolicy policy(patterns);
    std::vector<std::string_view> scratch;
    return policy.allows(path, scratch);
}

std::string host_platform_signature() {
    std::string platform;
#ifdef _WIN32
    platform = "windows";
#elif defined(__APPLE__)
    platform = "macos";
#elif defined(__FreeBSD__)
    platform = "freebsd";
#elif defined(__linux__)
    platform = "linux";
#else
    platform = "posix";
#endif
#if defined(__x86_64__) || defined(_M_X64)
    platform += "-x86_64";
#elif defined(__i386__) || defined(_M_IX86)
    platform += "-i386";
#elif defined(__aarch64__) || defined(_M_ARM64)
    platform += "-arm64";
#elif defined(__arm__) || defined(_M_ARM)
    platform += "-arm";
#elif defined(__powerpc64__)
    platform += "-ppc64";
#elif defined(__riscv) && (__riscv_xlen == 64)
    platform += "-riscv64";
#else
    platform += "-unknown";
#endif
    platform += "-" + std::to_string(sizeof(void*) * 8);
    return platform;
}

std::string file_mtime_signature(const fs::path& path) {
    std::error_code ec;
    const auto status = fs::symlink_status(path, ec);
    if (ec) return {};
    if (fs::is_symlink(status)) return "symlink";
    if (!fs::is_regular_file(status)) return {};
    const auto mtime = fs::last_write_time(path, ec);
    if (ec) return {};
    const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(mtime.time_since_epoch()).count();
    std::error_code size_ec;
    const auto size = fs::file_size(path, size_ec);
    if (size_ec) return {};
    return std::to_string(ns) + ":" + std::to_string(size);
}

bool SharedInputPatternCache::lookup(
    const std::string& key,
    std::shared_ptr<const std::map<std::string, InputEntry>>& value) {
    std::lock_guard<std::mutex> guard(mutex_);
    const auto found = entries_.find(key);
    if (found == entries_.end()) return false;
    value = found->second;
    return true;
}

void SharedInputPatternCache::store(
    const std::string& key,
    std::shared_ptr<const std::map<std::string, InputEntry>> value) {
    std::lock_guard<std::mutex> guard(mutex_);
    if (!value || entries_.count(key)) return;
    constexpr std::size_t kMaxCachedEntries = 2000000;
    if (total_entries_ + value->size() > kMaxCachedEntries) return;
    total_entries_ += value->size();
    entries_.emplace(key, std::move(value));
}

void SharedInputPatternCache::clear() {
    std::lock_guard<std::mutex> guard(mutex_);
    entries_.clear();
    total_entries_ = 0;
}

bool collect_inputs(const fs::path& root, const TaskDefinition& task,
                    std::map<std::string, InputEntry>& entries, std::string& error,
                    const std::filesystem::path& excluded_cache_root,
                    SharedInputHashCache* hash_cache,
                    SharedInputPatternCache* pattern_cache) {
    entries.clear();
    const auto& exclusions = task.inputs;
    auto append_key_part = [](std::string& key, const std::string& value) {
        key += std::to_string(value.size());
        key.push_back(':');
        key += value;
    };
    std::string exclusion_key;
    bool has_exclusions = false;
    for (const auto& ex : exclusions) {
        // Only exclusion rules change the effective scan/filter semantics of a
        // positive pattern; positive sibling patterns must not defeat cache reuse.
        if (!pattern_is_exclusion(ex)) continue;
        has_exclusions = true;
        append_key_part(exclusion_key, ex);
    }
    std::size_t positive_patterns = 0;
    for (const auto& pattern : task.inputs)
        if (!pattern_is_exclusion(pattern)) ++positive_patterns;
    for (const auto& pattern : task.inputs) {
        if (pattern_is_exclusion(pattern)) continue;
        const std::string body = pattern_body(pattern);
        if (pattern_cache != nullptr && positive_patterns > 1) {
            std::string key;
            append_key_part(key, root.generic_string());
            append_key_part(key, excluded_cache_root.generic_string());
            append_key_part(key, exclusion_key);
            append_key_part(key, body);
            std::shared_ptr<const std::map<std::string, InputEntry>> cached;
            if (pattern_cache->lookup(key, cached)) {
                for (const auto& item : *cached)
                    entries.emplace_hint(entries.end(), item.first, item.second);
                continue;
            }
            std::map<std::string, InputEntry> pattern_entries;
            if (!collect_input_pattern(root, body, pattern_entries, error,
                                       excluded_cache_root, exclusions, hash_cache))
                return false;
            auto snapshot = std::make_shared<const std::map<std::string, InputEntry>>(
                pattern_entries);
            pattern_cache->store(key, snapshot);
            for (const auto& item : pattern_entries)
                entries.emplace(item.first, item.second);
            continue;
        }
        if (!collect_input_pattern(root, body, entries, error,
                                   excluded_cache_root, exclusions, hash_cache))
            return false;
    }
    if (has_exclusions) {
        for (auto it = entries.begin(); it != entries.end();) {
            if (path_is_excluded(exclusions, it->first)) it = entries.erase(it);
            else ++it;
        }
    }
    return true;
}

SnapshotStatus collect_outputs(const fs::path& root, const TaskDefinition& task,
                                TaskCache* cache, bool publish_objects,
                                std::vector<OutputEntry>& entries,
                                std::uint64_t& bytes_written,
                                std::string& error, std::string& skip_reason,
                                const fs::path& excluded_cache_root) {
    entries.clear();
    bytes_written = 0;
    error.clear();
    skip_reason.clear();
    if (task.outputs.empty()) return SnapshotStatus::Ok;
    std::map<std::string, OutputEntry> collected;
    std::vector<fs::path> stale_restore_temps;

    auto add_entry = [&](const fs::path& absolute, const std::string& relative) -> SnapshotStatus {
        if (path_is_excluded(task.outputs, relative)) return SnapshotStatus::Ok;
        if (is_private_task_path(relative)) {
            skip_reason = "declared output is inside Nift/Git metadata: " + relative;
            return SnapshotStatus::Unsafe;
        }
        if (path_is_within(absolute, excluded_cache_root)) {
            skip_reason = "declared output is inside the task cache directory: " + relative;
            return SnapshotStatus::Unsafe;
        }
        if (is_restore_temp_path(absolute)) {
            stale_restore_temps.push_back(absolute);
            return SnapshotStatus::Ok;
        }
        if (output_ancestor_is_symlink(root, relative)) {
            skip_reason = "declared output path traverses a symlink: " + relative;
            return SnapshotStatus::Unsafe;
        }
        std::error_code ec;
        const auto status = fs::symlink_status(absolute, ec);
        if (ec) {
            if (!pattern_has_wildcard(relative)) {
                error = "declared output does not exist: " + relative;
                return SnapshotStatus::MissingLiteralOutput;
            }
            return SnapshotStatus::Ok;
        }
        OutputEntry entry;
        entry.path = relative;
        if (fs::is_symlink(status)) {
            entry.type = "symlink";
            const auto target = fs::read_symlink(absolute, ec);
            if (ec) {
                error = "cannot read output symlink " + relative;
                return SnapshotStatus::IoError;
            }
            entry.link_target = target.generic_string();
            std::error_code target_ec;
            entry.link_directory = fs::is_directory(fs::status(absolute, target_ec)) && !target_ec;
        } else if (fs::is_directory(status)) {
            entry.type = "directory";
        } else if (fs::is_regular_file(status)) {
            entry.type = "file";
            entry.mode = static_cast<unsigned>(fs::status(absolute, ec).permissions() & fs::perms::all);
            if (ec) {
                error = "cannot stat output " + relative;
                return SnapshotStatus::IoError;
            }
            if (publish_objects && cache != nullptr) {
                if (!cache->store_object_from_file(absolute, entry.sha256, entry.size, error))
                    return SnapshotStatus::IoError;
                bytes_written += entry.size;
            } else {
                if (!hash_file_into(absolute, entry.sha256, entry.size, error))
                    return SnapshotStatus::IoError;
            }
            entry.local_mtime = file_mtime_signature(absolute);
        } else {
            skip_reason = "declared output is not a regular file, directory or symlink: " + relative;
            return SnapshotStatus::Unsafe;
        }
        collected[relative] = std::move(entry);
        return SnapshotStatus::Ok;
    };

    auto scan_directory = [&](const fs::path& base, const std::string& relative_base,
                              bool include_self) -> SnapshotStatus {
        if (include_self) {
            const auto status = add_entry(base, relative_base);
            if (status != SnapshotStatus::Ok) return status;
        }
        std::error_code ec;
        fs::recursive_directory_iterator it(base, fs::directory_options::skip_permission_denied, ec), end;
        if (ec) {
            error = "cannot scan output directory " + relative_base;
            return SnapshotStatus::IoError;
        }
        for (; !ec && it != end; it.increment(ec)) {
            const auto link_status = it->symlink_status(ec);
            if (fs::is_directory(link_status) && !fs::is_symlink(link_status) &&
                (is_private_scan_dir(it->path()) ||
                 path_is_within(it->path(), excluded_cache_root))) {
                it.disable_recursion_pending();
                continue;
            }
            const std::string relative = relative_base + "/" +
                it->path().lexically_relative(base).generic_string();
            if (fs::is_directory(link_status) && !fs::is_symlink(link_status) &&
                path_is_excluded(task.outputs, relative)) {
                it.disable_recursion_pending();
                continue;
            }
            if (path_is_excluded(task.outputs, relative)) continue;
            const auto status = add_entry(it->path(), relative);
            if (status != SnapshotStatus::Ok) return status;
        }
        if (ec) {
            error = "cannot scan output directory " + relative_base + ": " + ec.message();
            return SnapshotStatus::IoError;
        }
        return SnapshotStatus::Ok;
    };

    for (const auto& pattern : task.outputs) {
        if (pattern_is_exclusion(pattern)) continue;
        const fs::path exact = root / pattern;
        if (!pattern_has_wildcard(pattern)) {
            std::error_code ec;
            const auto status = fs::symlink_status(exact, ec);
            if (ec || !fs::exists(status)) {
                error = "declared output does not exist: " + pattern;
                return SnapshotStatus::MissingLiteralOutput;
            }
            if (fs::is_directory(status) && !fs::is_symlink(status)) {
                const auto result = scan_directory(exact, pattern, true);
                if (result != SnapshotStatus::Ok) return result;
            } else {
                const auto result = add_entry(exact, pattern);
                if (result != SnapshotStatus::Ok) return result;
            }
            continue;
        }
        const std::string prefix = static_prefix_of(pattern);
        fs::path base = prefix.empty() ? root : root / prefix;
        std::error_code ec;
        if (!fs::exists(base, ec)) continue;
        if (fs::is_directory(base, ec) && !fs::is_symlink(fs::symlink_status(base, ec))) {
            const auto pat_segments = split_segments(pattern);
            fs::recursive_directory_iterator it(base, fs::directory_options::skip_permission_denied, ec), end;
            if (ec) {
                error = "cannot scan outputs for " + pattern;
                return SnapshotStatus::IoError;
            }
            for (; !ec && it != end; it.increment(ec)) {
                const auto link_status = it->symlink_status(ec);
                const std::string relative = it->path().lexically_relative(root).generic_string();
                if (fs::is_directory(link_status) && !fs::is_symlink(link_status) &&
                    (is_private_scan_dir(it->path()) ||
                     path_is_within(it->path(), excluded_cache_root) ||
                     path_is_excluded(task.outputs, relative))) {
                    it.disable_recursion_pending();
                    continue;
                }
                if (path_is_within(it->path(), excluded_cache_root)) continue;
                if (path_is_excluded(task.outputs, relative)) continue;
                if (!match_segments_strings(pat_segments, split_segments(relative))) continue;
                const auto result = add_entry(it->path(), relative);
                if (result != SnapshotStatus::Ok) return result;
            }
            if (ec) {
                error = "cannot scan outputs for " + pattern + ": " + ec.message();
                return SnapshotStatus::IoError;
            }
        } else {
            const std::string relative = base.lexically_relative(root).generic_string();
            if (match_segments_strings(split_segments(pattern), split_segments(relative))) {
                const auto result = add_entry(base, relative);
                if (result != SnapshotStatus::Ok) return result;
            }
        }
    }
    for (const auto& stale : stale_restore_temps) {
        std::error_code remove_ec;
        fs::remove(stale, remove_ec);
    }
    entries.reserve(collected.size());
    for (auto& item : collected) entries.push_back(std::move(item.second));
    return SnapshotStatus::Ok;
}

bool outputs_match_state(const fs::path& root, const std::vector<OutputEntry>& outputs,
                         std::string& reason_path, std::string& reason_type) {
    for (const auto& entry : outputs) {
        const fs::path path = root / entry.path;
        std::error_code ec;
        const auto status = fs::symlink_status(path, ec);
        if (ec || !fs::exists(status)) {
            reason_path = entry.path;
            reason_type = "output-missing";
            return false;
        }
        if (entry.type == "file") {
            if (!fs::is_regular_file(status)) {
                reason_path = entry.path;
                reason_type = "output-modified";
                return false;
            }
            const auto size = fs::file_size(path, ec);
            if (ec || size != entry.size) {
                reason_path = entry.path;
                reason_type = "output-modified";
                return false;
            }
            if (!entry.local_mtime.empty() && file_mtime_signature(path) != entry.local_mtime) {
                reason_path = entry.path;
                reason_type = "output-modified";
                return false;
            }
        } else if (entry.type == "directory") {
            if (!fs::is_directory(status)) {
                reason_path = entry.path;
                reason_type = "output-modified";
                return false;
            }
        } else if (entry.type == "symlink") {
            if (!fs::is_symlink(status)) {
                reason_path = entry.path;
                reason_type = "output-modified";
                return false;
            }
            const auto target = fs::read_symlink(path, ec);
            if (ec || target.generic_string() != entry.link_target) {
                reason_path = entry.path;
                reason_type = "output-modified";
                return false;
            }
        }
    }
    return true;
}

void refresh_output_signatures(const fs::path& root, std::vector<OutputEntry>& outputs) {
    for (auto& entry : outputs) {
        if (entry.type == "file")
            entry.local_mtime = file_mtime_signature(root / entry.path);
        else
            entry.local_mtime.clear();
    }
}

bool validate_manifest_outputs(const TaskDefinition& task, const CacheManifest& manifest,
                               std::string& error) {
    if (manifest.outputless != manifest.outputs.empty()) {
        error = "cache manifest outputless flag is inconsistent";
        return false;
    }
    if (!manifest.outputs.empty()) {
        if (!validate_and_sort_manifest_outputs(task, manifest.outputs, error)) return false;
    }
    // Literal declared outputs must be present in the manifest. Wildcard
    // patterns may legitimately match zero files.
    std::unordered_set<std::string_view> present;
    present.reserve(manifest.outputs.size());
    for (const auto& entry : manifest.outputs) present.insert(std::string_view(entry.path));
    for (const auto& pattern : task.outputs) {
        if (pattern_is_exclusion(pattern)) continue;
        if (path_is_excluded(task.outputs, pattern)) continue;
        if (!pattern_has_wildcard(pattern) && present.find(pattern) == present.end()) {
            error = "cache manifest is missing declared output: " + pattern;
            return false;
        }
    }
    return true;
}

bool remove_and_clean_output(const fs::path& root, const std::string& relative_path,
                             bool allow_directory, std::string& error) {
    return remove_task_owned_path(root, relative_path, allow_directory, error);
}

bool remove_stale_outputs(const fs::path& root, const TaskDefinition& task,
                          const std::vector<OutputEntry>& previous_outputs,
                          const std::vector<OutputEntry>& current_outputs,
                          std::string& error) {
    std::unordered_set<std::string_view> current;
    current.reserve(current_outputs.size());
    for (const auto& entry : current_outputs) current.insert(std::string_view(entry.path));
    OutputPatternPolicy policy(task.outputs);
    std::vector<std::string_view> scratch;
    std::vector<OutputEntry> stale;
    for (const auto& old_entry : previous_outputs) {
        if (current.find(std::string_view(old_entry.path)) != current.end()) continue;
        if (!policy.allows(old_entry.path, scratch)) continue;
        stale.push_back(old_entry);
    }
    std::sort(stale.begin(), stale.end(), [](const OutputEntry& a, const OutputEntry& b) {
        const auto count = [](const std::string& p) { return std::count(p.begin(), p.end(), '/'); };
        if (a.type == "directory" && b.type != "directory") return false;
        if (a.type != "directory" && b.type == "directory") return true;
        if (count(a.path) != count(b.path)) return count(a.path) > count(b.path);
        return a.path > b.path;
    });
    for (const auto& old_entry : stale) {
        if (!remove_task_owned_path(root, old_entry.path, old_entry.type == "directory", error))
            return false;
    }
    return true;
}

bool restore_outputs(const fs::path& root, const TaskDefinition& task,
                     const CacheManifest& manifest, TaskCache& cache,
                     const std::vector<OutputEntry>& previous_outputs,
                     std::uint64_t& artifacts_restored, std::uint64_t& bytes_read,
                     std::uint64_t& bytes_written, std::string& error,
                     const std::function<bool()>& cancelled,
                     int restore_workers) {
    artifacts_restored = 0;
    bytes_read = 0;
    bytes_written = 0;
    auto is_cancelled = [&]() { return cancelled && cancelled(); };
    if (is_cancelled()) { error = "cancelled"; return false; }
    const std::vector<OutputEntry>& outputs = manifest.outputs;
    if (!validate_and_sort_manifest_outputs(task, outputs, error)) return false;
    for (const auto& entry : outputs) {
        if (path_is_within(root / entry.path, cache.root())) {
            error = "cache manifest output is inside the task cache directory: " + entry.path;
            return false;
        }
    }
    std::unordered_set<std::string_view> old_paths;
    old_paths.reserve(previous_outputs.size());
    for (const auto& old : previous_outputs) old_paths.insert(std::string_view(old.path));

    // Reject any path component that resolves through a symlink before touching
    // the workspace.
    for (const auto& entry : outputs) {
        if (output_ancestor_is_symlink(root, entry.path)) {
            error = "cannot restore output through symlinked directory: " + entry.path;
            return false;
        }
    }

    struct StagedFile {
        const OutputEntry* entry;
        fs::path temp;
    };
    std::vector<StagedFile> staged_files;
    std::vector<fs::path> staged_cleanup;
    static std::atomic<unsigned long long> restore_sequence{0};
    const unsigned long long restore_pid =
#ifdef _WIN32
        static_cast<unsigned long long>(GetCurrentProcessId());
#else
        static_cast<unsigned long long>(nift_getpid());
#endif
    auto unique_temp = [&](const fs::path& destination) {
        fs::path temp;
        for (unsigned attempt = 0; attempt < 1000; ++attempt) {
            temp = destination;
            temp += ".nift-task-restore-" + std::to_string(restore_pid) + "-" +
                    std::to_string(restore_sequence.fetch_add(1, std::memory_order_relaxed)) + "-" +
                    std::to_string(attempt);
            std::error_code ec;
            if (!fs::exists(fs::symlink_status(temp, ec))) return temp;
        }
        return temp;
    };
    auto cleanup_staged = [&]() {
        for (const auto& temp : staged_cleanup) {
            std::error_code ec;
            fs::remove(temp, ec);
        }
        staged_cleanup.clear();
    };
    // Create parent directories once, shallow-to-deep order is unnecessary
    // here because create_directories handles parents.
    {
        std::set<fs::path> parents;
        for (const auto& entry : outputs) {
            if (entry.type != "file") continue;
            parents.insert((root / entry.path).parent_path());
        }
        for (const auto& parent : parents) {
            std::error_code ec;
            fs::create_directories(parent, ec);
            if (ec) {
                error = "cannot create output directory for " +
                        parent.lexically_relative(root).generic_string() + ": " + ec.message();
                return false;
            }
        }
    }
    std::unordered_map<std::string_view, const OutputEntry*> previous_by_path;
    previous_by_path.reserve(previous_outputs.size());
    for (const auto& old : previous_outputs)
        previous_by_path.emplace(std::string_view(old.path), &old);
    struct StagedSlot {
        const OutputEntry* entry = nullptr;
        fs::path temp;
        bool staged = false;
        bool failed = false;
        std::string error;
        std::uint64_t bytes_read = 0;
    };
    std::vector<StagedSlot> slots;
    slots.reserve(outputs.size());
    const bool may_have_existing_outputs = !previous_outputs.empty();
    for (const auto& entry : outputs) {
        if (entry.type != "file") continue;
        const fs::path destination = root / entry.path;
        std::error_code ec;
        bool already_correct = false;
        if (may_have_existing_outputs) {
            const auto status = fs::symlink_status(destination, ec);
            if (!ec && fs::is_regular_file(status)) {
                const auto size = fs::file_size(destination, ec);
                if (!ec && size == entry.size) {
                    bool metadata_matches = false;
#ifndef _WIN32
                    const auto perms = static_cast<unsigned>(fs::status(destination, ec).permissions() & fs::perms::all);
                    if (!ec && (perms & 0777) == (entry.mode & 0777)) {
#else
                    if (true) {
#endif
                        metadata_matches = true;
                    }
                    if (metadata_matches) {
                        const auto previous = previous_by_path.find(std::string_view(entry.path));
                        if (previous != previous_by_path.end() &&
                            previous->second->type == entry.type &&
                            previous->second->size == entry.size &&
                            previous->second->sha256 == entry.sha256 &&
                            previous->second->mode == entry.mode &&
                            !previous->second->local_mtime.empty() &&
                            file_mtime_signature(destination) == previous->second->local_mtime) {
                            // Local task state already verified this unchanged file
                            // after the previous successful restore/execution.
                            already_correct = true;
                        } else {
                            const auto hashed = nift::crypto::sha256_file(destination);
                            if (hashed.ok() && hashed.size == entry.size &&
                                nift::crypto::sha256_hex(hashed.digest) == entry.sha256) {
                                already_correct = true;
                            }
                        }
                    }
                }
            }
        }
        if (already_correct) continue;
        StagedSlot slot;
        slot.entry = &entry;
        slot.temp = unique_temp(destination);
        slots.push_back(std::move(slot));
    }
    int workers = restore_workers;
    if (workers <= 0) {
        const unsigned hw = std::thread::hardware_concurrency();
        workers = hw == 0 ? 1 : std::min<int>(4, static_cast<int>(hw));
    }
    workers = std::max(1, std::min<int>(workers, static_cast<int>(slots.size())));
    if (workers <= 1) {
        for (auto& slot : slots) {
            if (is_cancelled()) { error = "cancelled"; return false; }
            if (!write_staged_file(slot.temp, cache, *slot.entry, slot.bytes_read, slot.error)) {
                slot.failed = true;
                break;
            }
            slot.staged = true;
        }
    } else if (!slots.empty()) {
        std::atomic<std::size_t> next{0};
        std::atomic<bool> stop{false};
        std::vector<std::thread> pool;
        pool.reserve(static_cast<std::size_t>(workers));
        for (int t = 0; t < workers; ++t) {
            pool.emplace_back([&]() {
                for (;;) {
                    if (stop.load() || is_cancelled()) return;
                    const std::size_t idx = next.fetch_add(1, std::memory_order_relaxed);
                    if (idx >= slots.size()) return;
                    auto& slot = slots[idx];
                    if (!write_staged_file(slot.temp, cache, *slot.entry,
                                           slot.bytes_read, slot.error)) {
                        slot.failed = true;
                        stop.store(true);
                    } else {
                        slot.staged = true;
                    }
                }
            });
        }
        for (auto& thread : pool) thread.join();
    }
    for (auto& slot : slots) {
        if (slot.failed) {
            for (auto& cleanup_slot : slots) {
                if (cleanup_slot.staged) {
                    std::error_code cleanup_ec;
                    fs::remove(cleanup_slot.temp, cleanup_ec);
                }
            }
            error = (slot.error.empty() ? "cannot restore cached artifact" : slot.error) +
                    " (" + slot.entry->path + ")";
            return false;
        }
    }
    if (is_cancelled()) {
        for (auto& cleanup_slot : slots) {
            if (cleanup_slot.staged) {
                std::error_code cleanup_ec;
                fs::remove(cleanup_slot.temp, cleanup_ec);
            }
        }
        error = "cancelled";
        return false;
    }
    for (auto& slot : slots) {
        if (!slot.staged) continue;
        bytes_read += slot.bytes_read;
        staged_cleanup.push_back(slot.temp);
        staged_files.push_back(StagedFile{slot.entry, slot.temp});
    }

    // Remove stale task-owned outputs before materialising the new result.
    if (is_cancelled() || !remove_stale_outputs(root, task, previous_outputs, outputs, error)) {
        if (is_cancelled()) error = "cancelled";
        cleanup_staged();
        return false;
    }

    // Directories first, shallow to deep.
    std::vector<const OutputEntry*> directories;
    for (const auto& entry : outputs)
        if (entry.type == "directory") directories.push_back(&entry);
    std::sort(directories.begin(), directories.end(), [](const OutputEntry* a, const OutputEntry* b) {
        const auto count = [](const std::string& p) { return static_cast<std::size_t>(std::count(p.begin(), p.end(), '/')); };
        if (count(a->path) != count(b->path)) return count(a->path) < count(b->path);
        return a->path < b->path;
    });
    for (const auto* entry : directories) {
        if (is_cancelled()) { cleanup_staged(); error = "cancelled"; return false; }
        const fs::path destination = root / entry->path;
        std::error_code ec;
        const auto status = fs::symlink_status(destination, ec);
        if (!ec && fs::exists(status)) {
            if (fs::is_symlink(status) || !fs::is_directory(status)) {
                if (!old_paths.count(entry->path)) {
                    cleanup_staged();
                    error = "cannot restore directory over existing non-directory output: " + entry->path;
                    return false;
                }
                std::error_code remove_ec;
                fs::remove(destination, remove_ec);
                if (remove_ec) {
                    cleanup_staged();
                    error = "cannot replace task output path: " + entry->path;
                    return false;
                }
            }
        }
        fs::create_directories(destination, ec);
        if (ec) {
            cleanup_staged();
            error = "cannot create output directory " + entry->path + ": " + ec.message();
            return false;
        }
    }

    // Regular files: rename staged temporary over destination atomically.
    for (const auto& staged : staged_files) {
        if (is_cancelled()) { cleanup_staged(); error = "cancelled"; return false; }
        const fs::path destination = root / staged.entry->path;
        std::error_code ec;
        const auto status = fs::symlink_status(destination, ec);
        if (!ec && fs::exists(status) && fs::is_directory(status) && !fs::is_symlink(status)) {
            if (!old_paths.count(staged.entry->path)) {
                cleanup_staged();
                error = "cannot restore file over existing directory output: " + staged.entry->path;
                return false;
            }
            std::error_code remove_ec;
            fs::remove(destination, remove_ec);
            if (remove_ec) {
                cleanup_staged();
                error = "cannot replace task output directory: " + staged.entry->path;
                return false;
            }
        }
        ec.clear();
        fs::rename(staged.temp, destination, ec);
        if (ec) {
            cleanup_staged();
            error = "cannot install restored output " + staged.entry->path + ": " + ec.message();
            return false;
        }
        bytes_written += staged.entry->size;
        ++artifacts_restored;
    }

    // Symlinks: create at a unique temporary sibling, then rename into place.
    for (const auto& entry : outputs) {
        if (entry.type != "symlink") continue;
        if (is_cancelled()) { cleanup_staged(); error = "cancelled"; return false; }
        const fs::path destination = root / entry.path;
        std::error_code ec;
        {
            const auto existing = fs::symlink_status(destination, ec);
            if (!ec && fs::is_symlink(existing)) {
                const auto target = fs::read_symlink(destination, ec);
                if (!ec && target.generic_string() == entry.link_target) {
                    std::error_code target_ec;
                    const bool is_dir = fs::is_directory(fs::status(destination, target_ec)) && !target_ec;
                    if (is_dir == entry.link_directory) continue;
                }
            }
            ec.clear();
        }
        fs::create_directories(destination.parent_path(), ec);
        if (ec) {
            cleanup_staged();
            error = "cannot create directory for restored symlink " + entry.path;
            return false;
        }
        const fs::path temp = unique_temp(destination);
        if (entry.link_directory)
            fs::create_directory_symlink(entry.link_target, temp, ec);
        else
            fs::create_symlink(entry.link_target, temp, ec);
        if (ec) {
            cleanup_staged();
            error = "cannot stage symlink output " + entry.path + ": " + ec.message();
            return false;
        }
        staged_cleanup.push_back(temp);
        const auto status = fs::symlink_status(destination, ec);
        if (!ec && fs::exists(status)) {
            if (fs::is_directory(status) && !fs::is_symlink(status) && !old_paths.count(entry.path)) {
                cleanup_staged();
                error = "cannot restore symlink over existing directory output: " + entry.path;
                return false;
            }
#ifdef _WIN32
            std::error_code remove_ec;
            if (fs::is_directory(status) && !fs::is_symlink(status))
                fs::remove(destination, remove_ec);
            else
                fs::remove(destination, remove_ec);
            if (remove_ec) {
                cleanup_staged();
                error = "cannot replace existing task output: " + entry.path;
                return false;
            }
#endif
        }
        ec.clear();
        fs::rename(temp, destination, ec);
        if (ec) {
            // On case-insensitive or restricted filesystems, retry after removal.
            std::error_code remove_ec;
            fs::remove(destination, remove_ec);
            ec.clear();
            fs::rename(temp, destination, ec);
        }
        if (ec) {
            cleanup_staged();
            error = "cannot install symlink output " + entry.path + ": " + ec.message();
            return false;
        }
        ++artifacts_restored;
    }
    cleanup_staged();

    // Final state checks: every declared file exists and matches its manifest
    // size. This catches weird filesystem behaviour before dependants run.
    for (const auto& entry : outputs) {
        const fs::path destination = root / entry.path;
        std::error_code ec;
        const auto status = fs::symlink_status(destination, ec);
        if (ec || !fs::exists(status)) {
            error = "restored output is missing: " + entry.path;
            return false;
        }
        if (entry.type == "file") {
            if (!fs::is_regular_file(status) || fs::file_size(destination, ec) != entry.size) {
                error = "restored output does not match manifest: " + entry.path;
                return false;
            }
        }
    }
    return true;
}

} // namespace nift::tasks
