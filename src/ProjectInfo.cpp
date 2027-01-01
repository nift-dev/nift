#include "HostTrace.h"
#include "IdentityPublication.h"
#include <condition_variable>
#include "ProjectInfo.h"
#include "BuildCancel.h"
#include "rt/thread_owned.h"
#include "ReadObservation.h"
#include "RuntimeJson.h"
#include "ProjectInfoHost.h"
#include "ProjectOwnership.h"
#include "ProjectRead.h"
#include "Hooks.h"
#include <minify/Minify.h>
#include "BuildProgress.h"
#include "Console.h"
#include "FileSystem.h"
#include "JsonFile.h"
#include "Parser.h"
#include "BuildVmContext.h"
#include "FeatureFlags.h"
#include "rt/script_runner.h"
#include "WatchList.h"

#include <algorithm>
#include <array>
#include <cerrno>
#ifdef _WIN32
#include <process.h>
#endif
#ifndef _WIN32
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#if defined(__GLIBC__)
#include <malloc.h>
#endif
#endif
#include <chrono>
#include <charconv>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <cctype>
#include <cmath>
#include <limits>
#include <iostream>
#include <map>
#include <thread>
#include <unordered_set>
#include <cstdlib>
#ifndef _WIN32
#include <csignal>
#include <unistd.h>
#include <sys/mman.h>
#include <dirent.h>
#if defined(__SSE2__)
#include <emmintrin.h>
#endif
#endif

namespace fs = std::filesystem;
namespace {
void mem_stat(const char* phase);
bool read_failed_list(const fs::path&, std::unordered_set<std::string>&, std::unordered_set<std::string>* = nullptr);
std::string page_list_json(const std::unordered_set<std::string>&, const std::unordered_set<std::string>&);
}
#ifndef _WIN32
namespace { std::string simple_relative_directory(const std::string& directory); }
#endif
struct ProjectInfo::CompactCache {
    static constexpr std::uint32_t kComplex = 1;
    static constexpr std::uint32_t kGenericHash = 2;
    static constexpr std::uint32_t kHeaderAuthoritative = 1;
    static constexpr std::uint32_t kHeaderGenericSequence = 2;
    struct Header {
        char magic[16];
        std::uint32_t version = 1;
        std::uint32_t header_size = 0;
        std::uint32_t record_size = 0;
        std::uint32_t reserved = 0;
        std::uint64_t sequence_hash = 0;
        std::uint64_t tracked_count = 0;
        std::uint64_t string_count = 0;
        std::uint64_t string_offsets_offset = 0;
        std::uint64_t string_blob_offset = 0;
        std::uint64_t string_blob_size = 0;
        std::uint64_t dep_ids_offset = 0;
        std::uint64_t dep_count = 0;
        std::uint64_t lists_offset = 0;
        std::uint64_t list_count = 0;
        std::uint64_t list_ids_offset = 0;
        std::uint64_t list_id_count = 0;
        std::uint64_t records_offset = 0;
        std::uint64_t append_offset = 0;
        std::uint64_t append_size = 0;
        std::uint64_t total_size = 0;
        std::uint64_t payload_hash = 0;
        std::uint64_t header_hash = 0;
    };
    static_assert(sizeof(Header) == 176, "compact header layout");
    static std::uint64_t header_hash_value(Header header) {
        header.header_hash = 0;
        return filesystem::hash_bytes_update(filesystem::kHashBytesSeed, &header, sizeof(header));
    }
    struct PayloadHasher {
        std::uint64_t h = filesystem::kHashBytesSeed;
        unsigned char pending[8]{};
        std::size_t pending_size = 0;
        void update(const char* data, std::size_t size) {
            const auto* p = reinterpret_cast<const unsigned char*>(data);
            if (pending_size) {
                while (pending_size < 8 && size) { pending[pending_size++] = *p++; --size; }
                if (pending_size == 8) {
                    std::uint64_t word = 0; std::memcpy(&word, pending, 8);
                    h ^= word + 0x9e3779b97f4a7c15ull; h *= 0xbf58476d1ce4e5b9ull; h = (h << 27) | (h >> 37);
                    pending_size = 0;
                }
            }
            while (size >= 8) {
                std::uint64_t word = 0; std::memcpy(&word, p, 8);
                h ^= word + 0x9e3779b97f4a7c15ull; h *= 0xbf58476d1ce4e5b9ull; h = (h << 27) | (h >> 37);
                p += 8; size -= 8;
            }
            while (size--) pending[pending_size++] = *p++;
        }
        std::uint64_t finish() const {
            std::uint64_t out = h;
            for (std::size_t i = 0; i < pending_size; ++i) {
                out ^= static_cast<std::uint64_t>(pending[i]);
                out *= 0x100000001b3ull;
            }
            return out;
        }
    };
    static std::uint64_t payload_hash_value(const char* data, std::size_t size) {
        PayloadHasher hasher; hasher.update(data, size); return hasher.finish();
    }
    struct Record {
        std::uint64_t tracked_hash = 0;
        std::uint64_t hooks_hash = 0;
        std::int64_t mtime_seconds = 0;
        std::uint32_t mtime_nanoseconds = 0;
        std::uint32_t info_size = 0;
        std::uint32_t deps_offset = 0;
        std::uint16_t deps_count = 0;
        std::uint16_t flags = 0;
        std::uint32_t reqs_list = 0;
        std::uint32_t absent_list = 0;
        std::uint32_t pagination_pages = 0;
        std::uint32_t name_id = 0;
        std::uint32_t reserved = 0;
        std::uint32_t reserved2 = 0;
    };
    static_assert(sizeof(Record) == 64, "compact record layout");
    struct List { std::uint32_t offset = 0; std::uint32_t count = 0; };
    struct RawEntry {
        const char* name = nullptr;
        std::uint32_t name_length = 0;
        std::uint64_t tracked_hash = 0;
        std::uint64_t hooks_hash = 0;
        std::int64_t mtime_seconds = 0;
        std::uint32_t mtime_nanoseconds = 0;
        std::uint32_t info_size = 0;
        std::uint32_t flags = 0;
        std::uint32_t dep_count = 0;
        std::uint32_t req_count = 0;
        std::uint32_t absent_count = 0;
        const char* deps = nullptr;
        const char* reqs = nullptr;
        const char* absent = nullptr;
    };
    struct Entry {
        const Record* record = nullptr;
        const RawEntry* raw = nullptr;
        std::uint64_t tracked_hash() const { return record ? record->tracked_hash : raw->tracked_hash; }
        std::uint64_t hooks_hash() const { return record ? record->hooks_hash : raw->hooks_hash; }
        std::int64_t mtime_seconds() const { return record ? record->mtime_seconds : raw->mtime_seconds; }
        std::uint32_t mtime_nanoseconds() const { return record ? record->mtime_nanoseconds : raw->mtime_nanoseconds; }
        std::uint32_t flags() const { return record ? record->flags : raw->flags; }
        std::uint32_t pagination_pages() const { return record ? record->pagination_pages : 0; }
    };
    const char* data = nullptr;
    std::size_t size = 0;
#ifdef _WIN32
    std::string fallback;
#endif
    Header header{};
    const std::uint32_t* string_offsets = nullptr;
    const char* string_blob = nullptr;
    const std::uint32_t* dep_ids = nullptr;
    const List* lists = nullptr;
    const std::uint32_t* list_ids = nullptr;
    const Record* records = nullptr;
    const char* append = nullptr;
    void* mapping = nullptr;
    bool aligned = false;
    bool authoritative = false;
    std::unordered_map<std::string_view, RawEntry> append_entries;
#ifdef _WIN32
    std::string delta_fallback;
#endif
    void* delta_mapping = nullptr;
    std::size_t delta_size = 0;
    std::vector<std::uint32_t> by_name_table;
    std::size_t by_name_mask = 0;
    bool find_record_by_name(std::string_view name, std::uint32_t& index) const {
        if (by_name_table.empty()) return false;
        std::uint64_t hash = 1469598103934665603ull;
        for (const unsigned char c : name) { hash ^= c; hash *= 1099511628211ull; }
        std::size_t pos = static_cast<std::size_t>(hash) & by_name_mask;
        while (by_name_table[pos] != static_cast<std::uint32_t>(-1)) {
            const std::uint32_t candidate = by_name_table[pos];
            if (string(records[candidate].name_id) == name) { index = candidate; return true; }
            pos = (pos + 1) & by_name_mask;
        }
        return false;
    }
    ~CompactCache() {
#ifndef _WIN32
        if (mapping) ::munmap(mapping, size);
        if (delta_mapping) ::munmap(delta_mapping, delta_size);
#endif
    }
    std::string_view string(std::uint32_t id) const {
        const std::uint32_t begin = string_offsets[id];
        const std::uint32_t end = string_offsets[id + 1];
        return std::string_view(string_blob + begin, end - begin);
    }
    static bool walk_raw_strings(const char* begin, const char* limit, std::uint32_t count, std::string_view* out, const char** next) {
        const char* p = begin;
        for (std::uint32_t i = 0; i < count; ++i) {
            if (p + 4 > limit) return false;
            std::uint32_t length = 0;
            std::memcpy(&length, p, 4); p += 4;
            if (length > 1u << 20 || p + length > limit) return false;
            if (out) out[i] = std::string_view(p, length);
            p += length;
        }
        if (next) *next = p;
        return true;
    }
    template <typename Fn>
    void for_each_dep(const Entry& entry, Fn&& fn) const {
        if (entry.record) {
            const std::uint32_t* ids = dep_ids + entry.record->deps_offset;
            for (std::uint32_t i = 0; i < entry.record->deps_count; ++i) fn(string(ids[i]));
        } else if (entry.raw) {
            const char* p = entry.raw->deps;
            for (std::uint32_t i = 0; i < entry.raw->dep_count; ++i) {
                std::uint32_t length = 0; std::memcpy(&length, p, 4); p += 4;
                fn(std::string_view(p, length)); p += length;
            }
        }
    }
    template <typename Fn>
    void for_each_req(const Entry& entry, Fn&& fn) const {
        if (entry.record) {
            const List list = lists[entry.record->reqs_list];
            for (std::uint32_t i = 0; i < list.count; ++i) fn(string(list_ids[list.offset + i]));
        } else if (entry.raw) {
            const char* p = entry.raw->reqs;
            for (std::uint32_t i = 0; i < entry.raw->req_count; ++i) {
                std::uint32_t length = 0; std::memcpy(&length, p, 4); p += 4;
                fn(std::string_view(p, length)); p += length;
            }
        }
    }
    template <typename Fn>
    void for_each_absent(const Entry& entry, Fn&& fn) const {
        if (entry.record) {
            const List list = lists[entry.record->absent_list];
            for (std::uint32_t i = 0; i < list.count; ++i) fn(string(list_ids[list.offset + i]));
        } else if (entry.raw) {
            const char* p = entry.raw->absent;
            for (std::uint32_t i = 0; i < entry.raw->absent_count; ++i) {
                std::uint32_t length = 0; std::memcpy(&length, p, 4); p += 4;
                fn(std::string_view(p, length)); p += length;
            }
        }
    }
};
namespace {
// Compact page-state cache constant and wire format (native endianness; derived cache).
std::size_t info_pack_threshold() {
    static const std::size_t value = [] {
        const char* setting = std::getenv("NIFT_INFO_PACK_THRESHOLD");
        if (setting && *setting) {
            char* end = nullptr; unsigned long parsed = std::strtoul(setting, &end, 10);
            if (end && *end == '\0' && parsed > 0) return static_cast<std::size_t>(parsed);
        }
        return static_cast<std::size_t>(20000);
    }();
    return value;
}
constexpr char kCompactMagic[16] = {'N','I','F','T','S','T','A','T','1','\0','\0','\0','\0','\0','\0','\0'};
constexpr std::uint32_t kCompactVersion = 2;
struct RawRecordHeader {
    std::uint32_t name_length = 0;
    std::uint32_t flags = 0;
    std::uint64_t tracked_hash = 0;
    std::uint64_t hooks_hash = 0;
    std::int64_t mtime_seconds = 0;
    std::uint32_t mtime_nanoseconds = 0;
    std::uint32_t info_size = 0;
    std::uint32_t dep_count = 0;
    std::uint32_t req_count = 0;
    std::uint32_t absent_count = 0;
    std::uint32_t reserved = 0;
};
static_assert(sizeof(RawRecordHeader) == 56, "raw compact record header layout");
struct ActivePackShard {
    const ProjectInfo* project = nullptr;
    std::FILE* file = nullptr;
    std::string path;
    std::atomic<unsigned long long>* counter = nullptr;
    bool opened = false;
    bool wrote = false;
    ActivePackShard() = default;
    ActivePackShard(const ActivePackShard&) = delete;
    ActivePackShard& operator=(const ActivePackShard&) = delete;
    ~ActivePackShard() { close(); }
    bool ensure_open() {
        if (opened) return file != nullptr;
        opened = true;
        if (!project || !counter) return false;
        const auto id = counter->fetch_add(1, std::memory_order_relaxed);
        const std::string name = ".nift/public/.stat-shard-" + std::to_string(id) + ".tmp";
        path = (project->root / name).string();
        std::error_code ec;
        fs::create_directories(project->root / ".nift/public", ec);
        file = std::fopen(path.c_str(), "wb");
        if (file) std::setvbuf(file, nullptr, _IOFBF, 1 << 20);
        return file != nullptr;
    }
    void close() {
        if (file) { std::fclose(file); file = nullptr; }
    }
};
thread_local ActivePackShard* tls_active_pack_shard = nullptr;
std::string relative_parent_of(std::string_view relative) {
    const std::size_t slash = relative.find_last_of('/');
    if (slash == std::string_view::npos) return ".";
    if (slash == 0) return "/";
    return std::string(relative.substr(0, slash));
}
struct FastContentRelativeBuf { std::string value; };
struct FastOutputRelativeBuf { std::string value; };
std::string_view relative_parent_view(std::string_view relative) {
    const std::size_t slash = relative.find_last_of('/');
    if (slash == std::string_view::npos) return ".";
    if (slash == 0) return "/";
    return relative.substr(0, slash);
}
bool dependency_mtime_matches(const filesystem::DependencyStatus& status, std::int64_t sec, std::uint32_t nsec) {
    return status.exists && !status.error && status.mtime.seconds == sec && status.mtime.nanoseconds == nsec;
}
constexpr char kDirSnapshotMagic[16] = {'N','I','F','T','D','I','R','1','\0','\0','\0','\0','\0','\0','\0','\0'};

std::uint64_t compact_hash_string(std::uint64_t h, std::string_view value) {
    const std::uint64_t length = value.size();
    h = filesystem::hash_bytes_update(h, &length, sizeof(length));
    if (!value.empty()) h = filesystem::hash_bytes_update(h, value.data(), value.size());
    return h;
}
#if defined(__GNUC__)
#define NIFT_TEMPLATE_INLINE inline __attribute__((always_inline))
#else
#define NIFT_TEMPLATE_INLINE inline
#endif
NIFT_TEMPLATE_INLINE std::uint64_t compact_hash_word(std::uint64_t h, const unsigned char* p) {
    std::uint64_t word = 0;
    std::memcpy(&word, p, sizeof(word));
    h ^= word + 0x9e3779b97f4a7c15ull;
    h *= 0xbf58476d1ce4e5b9ull;
    return (h << 27) | (h >> 37);
}
NIFT_TEMPLATE_INLINE std::uint64_t compact_hash_bytes_fast(std::uint64_t h, const void* data, std::size_t size) {
    const auto* p = static_cast<const unsigned char*>(data);
    while (size >= 32) {
        h = compact_hash_word(h, p);
        h = compact_hash_word(h, p + 8);
        h = compact_hash_word(h, p + 16);
        h = compact_hash_word(h, p + 24);
        p += 32;
        size -= 32;
    }
    while (size >= 8) {
        h = compact_hash_word(h, p);
        p += 8;
        size -= 8;
    }
    if (size) {
        std::uint64_t tail = 0;
        std::memcpy(&tail, p, size);
        h ^= tail + 0x9e3779b97f4a7c15ull;
        h *= 0xbf58476d1ce4e5b9ull;
        h = (h << 27) | (h >> 37);
    }
    return h;
}
NIFT_TEMPLATE_INLINE std::uint64_t compact_hash_string_fast(std::uint64_t h, std::string_view value) {
    const std::uint64_t length = value.size();
    h = compact_hash_bytes_fast(h, &length, sizeof(length));
    if (!value.empty()) h = compact_hash_bytes_fast(h, value.data(), value.size());
    return h;
}
bool effective_page_minify(const TrackedInfo& info, const Config& config) {
    if (info.minify_value().has_value()) return *info.minify_value();
    if (config.minify_exts.empty()) return false;
    std::string extension = info.output_ext_value().empty() ? config.output_ext : info.output_ext_value();
    for (char& c : extension)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return config.minify_exts.count(extension) != 0;
}

std::uint64_t compact_tracked_hash(const Config& config, const TrackedInfo& info,
                                   std::string_view content_rel, std::string_view output_rel,
                                   bool effective_minify, bool generic_hash = false) {
    std::uint64_t h = filesystem::kHashBytesSeed;
    auto hash_string = [&](std::string_view value) {
        h = generic_hash ? compact_hash_string_fast(h, value) : compact_hash_string(h, value);
    };
    hash_string(info.name);
    hash_string(info.title);
    hash_string(info.template_path);
    hash_string(content_rel);
    hash_string(output_rel);
    const std::uint64_t flags = (effective_minify ? 1u : 0u) | (info.paginate_value().has_value() ? 2u : 0u);
    const std::int32_t minify_version = effective_minify ? minify::format_version : 0;
    if (generic_hash) {
        h = compact_hash_bytes_fast(h, &flags, sizeof(flags));
        h = compact_hash_bytes_fast(h, &minify_version, sizeof(minify_version));
        h ^= h >> 33;
        h *= 0xff51afd7ed558ccdull;
        h ^= h >> 33;
    } else {
        h = filesystem::hash_bytes_update(h, &flags, sizeof(flags));
        h = filesystem::hash_bytes_update(h, &minify_version, sizeof(minify_version));
    }
    const std::string_view engine = nift::flags::resolved_template_engine(config.template_engine);
    if (engine != "legacy") hash_string(engine);
    return h;
}
std::uint64_t compact_hooks_hash(std::string_view hooks_signature, bool generic_hash) {
    return generic_hash ? compact_hash_string_fast(filesystem::kHashBytesSeed, hooks_signature)
                        : compact_hash_string(filesystem::kHashBytesSeed, hooks_signature);
}
std::uint64_t compact_sequence_hash(const std::vector<TrackedInfo>& tracked, bool generic_hash = false) {
    std::uint64_t h = filesystem::kHashBytesSeed;
    for (const auto& info : tracked)
        h = generic_hash ? compact_hash_string_fast(h, info.name) : compact_hash_string(h, info.name);
    if (generic_hash) { h ^= h >> 33; h *= 0xff51afd7ed558ccdull; h ^= h >> 33; }
    return h;
}
bool compact_parse_raw_header(const char* data, std::size_t size, std::size_t& pos,
                              RawRecordHeader& header, const char*& name, const char*& deps,
                              const char*& reqs, const char*& absent) {
    if (pos > size || size - pos < sizeof(RawRecordHeader)) return false;
    std::memcpy(&header, data + pos, sizeof(header));
    pos += sizeof(header);
    if ((header.flags & ~3u) != 0 ||
        header.mtime_nanoseconds >= 1000000000u || header.reserved != 0 ||
        header.name_length == 0 || header.name_length > (1u << 20) ||
        header.dep_count > (1u << 24) || header.req_count > (1u << 24) ||
        header.absent_count > (1u << 24)) return false;
    if (header.name_length > size - pos) return false;
    name = data + pos; pos += header.name_length;
    auto skip = [&](std::uint32_t count, const char*& start) -> bool {
        start = data + pos;
        for (std::uint32_t i = 0; i < count; ++i) {
            if (size - pos < 4) return false;
            std::uint32_t length = 0; std::memcpy(&length, data + pos, 4); pos += 4;
            if (length > (1u << 20) || length > size - pos) return false;
            pos += length;
        }
        return true;
    };
    return skip(header.dep_count, deps) && skip(header.req_count, reqs) && skip(header.absent_count, absent);
}
}

constexpr char kPackDeltaMagic[16] = {'N','I','F','T','P','D','E','L','2','\0','\0','\0','\0','\0','\0','\0'};
constexpr std::size_t kPackDeltaHeaderSize = 56;
constexpr std::uint64_t kPackDeltaCompactThreshold = 1ull << 20;
fs::path pack_delta_path(const fs::path& root) { return root / ".nift/public/page-cache-delta.bin"; }

std::uint64_t pack_delta_header_hash(const unsigned char* header) {
    return filesystem::hash_bytes_update(filesystem::kHashBytesSeed, header, 48);
}

// Base page-cache identity stored in the delta header. A page-cache rewrite
// from another version/tool invalidates the overlay instead of letting an old
// targeted record outrank newer full-build metadata.
bool pack_delta_base_identity(const fs::path& root, std::uint64_t& total_size, std::uint64_t& payload_hash) {
    total_size = 0; payload_hash = 0;
    const fs::path path = root / ".nift/public/page-cache.bin";
    std::FILE* in = std::fopen(path.string().c_str(), "rb");
    if (!in) return false;
    unsigned char raw[176]{};
    const bool got = std::fread(raw, 1, sizeof(raw), in) == sizeof(raw);
    std::fclose(in);
    if (!got) return false;
    const std::uint32_t header_size = [&] { std::uint32_t v=0; std::memcpy(&v, raw+20, 4); return v; }();
    const std::uint32_t record_size = [&] { std::uint32_t v=0; std::memcpy(&v, raw+24, 4); return v; }();
    if (std::memcmp(raw, kCompactMagic, 16) != 0 || header_size != sizeof(raw) || record_size != 64) return false;
    std::uint64_t stored_header_hash = 0;
    std::memcpy(&stored_header_hash, raw + 168, 8);
    std::uint64_t zero = 0;
    std::memcpy(raw + 168, &zero, 8);
    if (filesystem::hash_bytes_update(filesystem::kHashBytesSeed, raw, sizeof(raw)) != stored_header_hash) return false;
    std::memcpy(&total_size, raw + 152, 8);
    std::memcpy(&payload_hash, raw + 160, 8);
    return true;
}

constexpr char kAuthFastMagic[16] = {'N','I','F','T','A','U','T','H','F','A','S','T','1',0,0,0};
constexpr std::size_t kAuthFastSize = 16 + 2*4 + 14*8;
struct AuthFastSidecar {
    char magic[16]{};
    std::uint32_t version = 1;
    std::uint32_t reserved = 0;
    std::uint64_t page_header_hash = 0;
    std::uint64_t page_payload_hash = 0;
    std::uint64_t delta_hash = 0;
    std::uint64_t delta_size = 0;
    std::uint64_t source_hash = 0;
    std::uint64_t config_hash = 0;
    std::uint64_t source_size = 0;
    std::uint64_t source_digest = 0;
    std::uint64_t tracked_count = 0;
    std::uint64_t config_fingerprint = 0;
    std::uint64_t mtime_seconds = 0;
    std::uint64_t ctime_seconds = 0;
    std::uint64_t times = 0;
    std::uint64_t checksum = 0;
};
static_assert(sizeof(AuthFastSidecar) == kAuthFastSize, "authoritative fast sidecar layout");
fs::path auth_fast_path(const fs::path& root) { return root / ".nift/public/authoritative-fast.bin"; }
std::uint64_t auth_fast_checksum(AuthFastSidecar value) {
    value.checksum = 0;
    return filesystem::hash_bytes(std::string(reinterpret_cast<const char*>(&value), sizeof(value)));
}
void append_fp(std::string& out, std::string_view value) {
    const std::uint64_t size = value.size();
    out.append(reinterpret_cast<const char*>(&size), sizeof(size));
    out.append(value);
}
std::uint64_t auth_config_fingerprint(const Config& config, const std::string& target) {
    std::string blob;
    append_fp(blob, config.content_dir); append_fp(blob, config.content_ext);
    append_fp(blob, config.output_dir); append_fp(blob, config.output_ext);
    append_fp(blob, config.default_template); append_fp(blob, config.incremental_mode);
    append_fp(blob, nift::flags::resolved_template_engine(config.template_engine));
    append_fp(blob, target);
    const char opt = config.optional_content ? '1' : '0';
    append_fp(blob, std::string_view(&opt, 1));
    const char strict = config.strict_values ? '1' : '0';
    append_fp(blob, std::string_view(&strict, 1));
    for (const auto& value : config.minify_exts) append_fp(blob, value);
    for (const auto& [key, value] : config.contracts) { append_fp(blob, key); append_fp(blob, value); }
    for (const auto& value : config.schema_files) append_fp(blob, value);
    for (const auto& value : config.taxonomy_files) append_fp(blob, value);
    for (const auto& [key, value] : config.build_hooks) { append_fp(blob, key); append_fp(blob, value); }
    append_fp(blob, std::to_string(minify::format_version));
    return filesystem::hash_bytes(blob);
}
bool read_auth_fast_sidecar(const fs::path& root, AuthFastSidecar& out) {
    auto bytes = filesystem::read_file_checked(auth_fast_path(root));
    if (!bytes || bytes->size() != sizeof(AuthFastSidecar)) return false;
    std::memcpy(&out, bytes->data(), sizeof(out));
    if (std::memcmp(out.magic, kAuthFastMagic, sizeof(out.magic)) != 0 ||
        out.version != 1 || out.reserved != 0 || out.checksum != auth_fast_checksum(out)) return false;
    return true;
}

// Reads complete, checksum-valid delta entries. A missing file is empty and
// clean; a corrupt header or trailing partial entry stops at the last valid
// boundary and reports the file as unclean (so the next append heals it).
void read_pack_delta_entries(const fs::path& root, std::vector<std::string>& payloads, bool* clean = nullptr,
                             std::uint64_t expected_total = 0, std::uint64_t expected_hash = 0) {
    payloads.clear();
    if (clean) *clean = true;
    auto bytes = filesystem::read_file_checked(pack_delta_path(root));
    if (!bytes) { if (clean) *clean = false; return; }
    if (bytes->size() < kPackDeltaHeaderSize || std::memcmp(bytes->data(), kPackDeltaMagic, 16) != 0) {
        if (clean) *clean = false;
        return;
    }
    const unsigned char* header = reinterpret_cast<const unsigned char*>(bytes->data());
    std::uint64_t stored_header_hash = 0;
    std::memcpy(&stored_header_hash, header + 48, 8);
    if (stored_header_hash != pack_delta_header_hash(header)) {
        if (clean) *clean = false;
        return;
    }
    std::uint64_t base_total = 0, base_hash = 0, valid_size = 0, entry_count = 0;
    std::memcpy(&base_total, header + 16, 8);
    std::memcpy(&base_hash, header + 24, 8);
    std::memcpy(&valid_size, header + 32, 8);
    std::memcpy(&entry_count, header + 40, 8);
    if (expected_total != 0 || expected_hash != 0) {
        if (base_total != expected_total || base_hash != expected_hash) {
            if (clean) *clean = false;
            return;
        }
    }
    if (valid_size < kPackDeltaHeaderSize) {
        if (clean) *clean = false;
        return;
    }
    std::uint64_t parse_limit = valid_size;
    if (valid_size > bytes->size()) { parse_limit = bytes->size(); if (clean) *clean = false; }
    if (valid_size != bytes->size() && clean) *clean = false;
    const std::string& data = *bytes;
    std::size_t pos = kPackDeltaHeaderSize;
    std::uint64_t parsed = 0;
    while (pos < parse_limit) {
        if (pos + 12 > parse_limit) { if (clean) *clean = false; break; }
        std::uint32_t length = 0; std::uint64_t checksum = 0;
        std::memcpy(&length, data.data() + pos, 4);
        std::memcpy(&checksum, data.data() + pos + 4, 8);
        pos += 12;
        if (length > (1u << 24) || length > parse_limit - pos) { if (clean) *clean = false; break; }
        const std::uint64_t actual = filesystem::hash_bytes_update(filesystem::kHashBytesSeed,
            data.data() + pos, length);
        if (actual != checksum) { if (clean) *clean = false; break; }
        payloads.emplace_back(data.data() + pos, length);
        pos += length;
        ++parsed;
    }
    if (pos != parse_limit || parsed != entry_count) {
        if (clean) *clean = false;
    }
}

// Validates a complete delta file without retaining its payloads. Used by the
// in-place append path during cancellation and deferred compaction so large
// overlays do not need a second in-memory copy of every record.
bool validate_pack_delta_file(const fs::path& path, std::uint64_t expected_total,
                              std::uint64_t expected_hash, std::uint64_t& entry_count) {
    entry_count = 0;
    std::error_code ec;
    const std::uint64_t file_size = static_cast<std::uint64_t>(fs::file_size(path, ec));
    if (ec) return false;
    std::FILE* in = std::fopen(path.string().c_str(), "rb");
    if (!in) return false;
    unsigned char header[kPackDeltaHeaderSize]{};
    bool ok = std::fread(header, 1, sizeof(header), in) == sizeof(header);
    if (ok) {
        if (std::memcmp(header, kPackDeltaMagic, 16) != 0) ok = false;
        std::uint64_t stored_header_hash = 0;
        std::memcpy(&stored_header_hash, header + 48, 8);
        if (ok && stored_header_hash != pack_delta_header_hash(header)) ok = false;
        std::uint64_t base_total = 0, base_hash = 0, valid_size = 0, count = 0;
        std::memcpy(&base_total, header + 16, 8);
        std::memcpy(&base_hash, header + 24, 8);
        std::memcpy(&valid_size, header + 32, 8);
        std::memcpy(&count, header + 40, 8);
        if (ok && (base_total != expected_total || base_hash != expected_hash)) ok = false;
        if (ok && (valid_size != file_size || valid_size < kPackDeltaHeaderSize)) ok = false;
        std::uint64_t pos = kPackDeltaHeaderSize;
        std::uint64_t parsed = 0;
        std::vector<unsigned char> buffer;
        while (ok && pos < valid_size) {
            if (pos + 12 > valid_size) { ok = false; break; }
            std::uint32_t length = 0; std::uint64_t checksum = 0;
            unsigned char entry_header[12]{};
            if (std::fread(entry_header, 1, 12, in) != 12) { ok = false; break; }
            std::memcpy(&length, entry_header, 4);
            std::memcpy(&checksum, entry_header + 4, 8);
            if (length > (1u << 24) || length > valid_size - pos - 12) { ok = false; break; }
            buffer.resize(length);
            if (length != 0 && std::fread(buffer.data(), 1, length, in) != length) { ok = false; break; }
            if (filesystem::hash_bytes_update(filesystem::kHashBytesSeed, buffer.data(), length) != checksum) {
                ok = false; break;
            }
            pos += 12 + length;
            ++parsed;
        }
        if (ok && (pos != valid_size || parsed != count)) ok = false;
        if (ok) entry_count = count;
    }
    if (std::fclose(in) != 0) ok = false;
    return ok;
}

bool write_pack_delta_file(const fs::path& root, std::uint64_t base_total, std::uint64_t base_hash,
                           const std::vector<std::string>& payloads) {
    std::error_code ec;
    fs::create_directories(root / ".nift/public", ec);
    const fs::path path = pack_delta_path(root);
    static std::atomic<unsigned long long> delta_temp_counter{0};
#ifdef _WIN32
    const unsigned long long pid = static_cast<unsigned long long>(::_getpid());
#else
    const unsigned long long pid = static_cast<unsigned long long>(::getpid());
#endif
    const fs::path temp = path.parent_path() /
        ("page-cache-delta.bin.nift-tmp-" + std::to_string(pid) + "-" + std::to_string(delta_temp_counter.fetch_add(1)));
    const std::string temp_native = temp.string();
    std::FILE* out = std::fopen(temp_native.c_str(), "wb");
    if (!out) return false;
    std::setvbuf(out, nullptr, _IOFBF, 1 << 20);
    unsigned char header[kPackDeltaHeaderSize]{};
    std::memcpy(header, kPackDeltaMagic, 16);
    std::memcpy(header + 16, &base_total, 8);
    std::memcpy(header + 24, &base_hash, 8);
    bool ok = std::fwrite(header, 1, sizeof(header), out) == sizeof(header);
    std::uint64_t size = kPackDeltaHeaderSize;
    std::uint64_t count = 0;
    for (const auto& payload : payloads) {
        if (!ok) break;
        if (payload.size() > (1u << 24)) { ok = false; break; }
        const std::uint32_t length = static_cast<std::uint32_t>(payload.size());
        const std::uint64_t checksum = filesystem::hash_bytes_update(filesystem::kHashBytesSeed,
            payload.data(), payload.size());
        ok = std::fwrite(&length, 1, 4, out) == 4 &&
             std::fwrite(&checksum, 1, 8, out) == 8 &&
             (payload.empty() || std::fwrite(payload.data(), 1, payload.size(), out) == payload.size());
        size += 12 + payload.size();
        ++count;
    }
    if (ok) {
        std::memcpy(header + 32, &size, 8);
        std::memcpy(header + 40, &count, 8);
        const std::uint64_t header_hash = pack_delta_header_hash(header);
        std::memcpy(header + 48, &header_hash, 8);
        ok = std::fseek(out, 0, SEEK_SET) == 0 && std::fwrite(header, 1, sizeof(header), out) == sizeof(header);
    }
    if (std::fclose(out) != 0) ok = false;
    if (!ok) { fs::remove(temp, ec); return false; }
    if (!filesystem::replace_file_atomic(temp, path)) { fs::remove(temp, ec); return false; }
    return true;
}

std::vector<std::string> compact_pack_delta_payloads(std::vector<std::string>&& payloads) {
    std::unordered_map<std::string, std::size_t> latest;
    latest.reserve(payloads.size());
    for (std::size_t i = 0; i < payloads.size(); ++i) {
        std::size_t pos = 0;
        RawRecordHeader raw{};
        const char* name = nullptr; const char* deps = nullptr; const char* reqs = nullptr; const char* absent = nullptr;
        if (!compact_parse_raw_header(payloads[i].data(), payloads[i].size(), pos, raw, name, deps, reqs, absent) ||
            pos != payloads[i].size()) continue;
        latest[std::string(name, raw.name_length)] = i;
    }
    std::vector<std::string> out;
    out.reserve(latest.size());
    for (std::size_t i = 0; i < payloads.size(); ++i) {
        std::size_t pos = 0;
        RawRecordHeader raw{};
        const char* name = nullptr; const char* deps = nullptr; const char* reqs = nullptr; const char* absent = nullptr;
        if (!compact_parse_raw_header(payloads[i].data(), payloads[i].size(), pos, raw, name, deps, reqs, absent) ||
            pos != payloads[i].size()) continue;
        const auto found = latest.find(std::string(name, raw.name_length));
        if (found != latest.end() && found->second == i) out.push_back(std::move(payloads[i]));
    }
    return out;
}

bool append_pack_delta_entries(const fs::path& root, const std::vector<std::string>& payloads, bool compact = true) {
    if (payloads.empty()) return true;
    std::uint64_t base_total = 0, base_hash = 0;
    if (!pack_delta_base_identity(root, base_total, base_hash)) return false;
    const fs::path path = pack_delta_path(root);
    std::error_code ec;
    const bool exists = fs::exists(path, ec) && !ec;
    std::vector<std::string> existing;
    std::uint64_t existing_count = 0;
    bool clean = true;
    if (exists) {
        if (compact) {
            read_pack_delta_entries(root, existing, &clean, base_total, base_hash);
            existing_count = existing.size();
        } else {
            clean = validate_pack_delta_file(path, base_total, base_hash, existing_count);
            if (!clean) {
                read_pack_delta_entries(root, existing, nullptr, base_total, base_hash);
            }
        }
    }
    if (!exists || !clean) {
        existing.insert(existing.end(), payloads.begin(), payloads.end());
        if (compact) existing = compact_pack_delta_payloads(std::move(existing));
        return write_pack_delta_file(root, base_total, base_hash, existing);
    }
    // The committed delta is fully valid. Append in place; the existing file
    // is bounded by compaction (<=1 MiB), so validation above is cheap.
    const std::uint64_t old_size = static_cast<std::uint64_t>(fs::file_size(path, ec));
    if (ec) return false;
    const std::string native = path.string();
    std::FILE* in = std::fopen(native.c_str(), "rb");
    if (!in) return false;
    unsigned char old_header[kPackDeltaHeaderSize]{};
    const bool old_header_ok = std::fread(old_header, 1, sizeof(old_header), in) == sizeof(old_header);
    std::fclose(in);
    if (!old_header_ok) return false;
    std::FILE* out = std::fopen(native.c_str(), "r+b");
    if (!out) return false;
    std::setvbuf(out, nullptr, _IOFBF, 1 << 20);
    bool ok = std::fseek(out, static_cast<long>(old_size), SEEK_SET) == 0;
    std::uint64_t new_size = old_size;
    std::uint64_t added = 0;
    for (const auto& payload : payloads) {
        if (!ok) break;
        if (payload.size() > (1u << 24)) { ok = false; break; }
        const std::uint32_t length = static_cast<std::uint32_t>(payload.size());
        const std::uint64_t checksum = filesystem::hash_bytes_update(filesystem::kHashBytesSeed,
            payload.data(), payload.size());
        ok = std::fwrite(&length, 1, 4, out) == 4 &&
             std::fwrite(&checksum, 1, 8, out) == 8 &&
             (payload.empty() || std::fwrite(payload.data(), 1, payload.size(), out) == payload.size());
        new_size += 12 + payload.size();
        ++added;
    }
    if (ok && std::fflush(out) == 0) {
        unsigned char header[kPackDeltaHeaderSize]{};
        std::memcpy(header, kPackDeltaMagic, 16);
        std::memcpy(header + 16, &base_total, 8);
        std::memcpy(header + 24, &base_hash, 8);
        const std::uint64_t new_count = existing_count + added;
        std::memcpy(header + 32, &new_size, 8);
        std::memcpy(header + 40, &new_count, 8);
        const std::uint64_t header_hash = pack_delta_header_hash(header);
        std::memcpy(header + 48, &header_hash, 8);
        ok = std::fseek(out, 0, SEEK_SET) == 0 && std::fwrite(header, 1, sizeof(header), out) == sizeof(header);
    } else ok = false;
    if (std::fclose(out) != 0) ok = false;
    if (!ok) {
        // Preserve the previous committed prefix rather than deleting all
        // valid metadata when only the new append failed.
        std::FILE* restore = std::fopen(native.c_str(), "r+b");
        if (restore) {
            std::fseek(restore, static_cast<long>(old_size), SEEK_SET);
            // truncate via resize after header restore
            std::fclose(restore);
        }
        fs::resize_file(path, old_size, ec);
        std::FILE* h = std::fopen(native.c_str(), "r+b");
        if (h) {
            std::fseek(h, 0, SEEK_SET);
            std::fwrite(old_header, 1, sizeof(old_header), h);
            std::fclose(h);
        } else {
            fs::remove(path, ec);
        }
        return false;
    }
    if (new_size <= kPackDeltaCompactThreshold || !compact) return true;
    existing.insert(existing.end(), payloads.begin(), payloads.end());
    // If the in-place append wrote the records, reloading is unnecessary:
    // compact from the validated prefix + new payloads.
    auto compacted = compact_pack_delta_payloads(std::move(existing));
    return write_pack_delta_file(root, base_total, base_hash, compacted);
}

namespace {
// D-020 test seam (feature-build-recovery): NIFT_TEST_CRASH_AT=<point>[:<page>]
// SIGKILLs the process at a named point of the build epoch, so tests can prove
// recovery from every distinguishable interruption deterministically. Unset in
// normal use (one getenv per process).
// v4.24 cancellation test seam: pause at a named build point until the test
// writes the ready marker and sends SIGINT/SIGTERM (or the timeout elapses).
// Unset in normal use; the ready path comes from NIFT_TEST_PAUSE_READY.
void test_cancel_pause(const char* point, const std::string& page = std::string()) {
    static const char* const spec = std::getenv("NIFT_TEST_PAUSE_AT");
    if (!spec || !*spec) return;
    const std::string value(spec);
    const std::size_t colon = value.find(':');
    if (value.substr(0, colon) != point) return;
    if (colon != std::string::npos && value.substr(colon + 1) != page) return;
    const char* ready = std::getenv("NIFT_TEST_PAUSE_READY");
    if (ready && *ready) {
        std::ofstream out(ready, std::ios::binary | std::ios::trunc);
        out << point << '\n';
    }
    const char* timeout_text = std::getenv("NIFT_TEST_PAUSE_MS");
    long long wait_ms = 30000;
    if (timeout_text && *timeout_text) {
        char* end = nullptr;
        const long long parsed = std::strtoll(timeout_text, &end, 10);
        if (end && *end == '\0' && parsed > 0) wait_ms = parsed;
    }
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(wait_ms);
    while (!build_cancel::requested() && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
}

void test_hold_cancelled() {
    const char* setting = std::getenv("NIFT_TEST_HOLD_CANCEL_MS");
    if (!setting || !*setting) return;
    char* end = nullptr;
    const long long ms = std::strtoll(setting, &end, 10);
    if (end && *end == '\0' && ms > 0 && build_cancel::requested())
        std::this_thread::sleep_for(std::chrono::milliseconds(ms));
}

void test_crash_point(const char* point, const std::string& page = std::string()) {
    static const char* const spec = std::getenv("NIFT_TEST_CRASH_AT");
    if (!spec || !*spec) return;
    const std::string value(spec);
    const std::size_t colon = value.find(':');
    if (value.substr(0, colon) != point) return;
    if (colon != std::string::npos && value.substr(colon + 1) != page) return;
    std::cout.flush();
    std::cerr.flush();
#ifdef _WIN32
    std::_Exit(137); // no destructors, no atexit: as abrupt as a kill for the epoch
#else
    ::kill(::getpid(), SIGKILL);
#endif
}

// DAG outputs can be read through symlinks. Share their cache identity while
// preserving the ordinary no-dependency path and retaining lexical fallback.
std::string build_cache_key(const fs::path& path, bool canonical) {
    if (canonical) {
        const auto resolved = filesystem::resolved_path(path);
        if (resolved) return resolved->generic_string();
    }
    return path.lexically_normal().generic_string();
}

std::string build_script_signature(const TrackedInfo& info) {
    std::string signature;
    for (const auto* hooks : {&info.build_hooks_value(), &info.pipeline().discovered_hooks})
        for (const auto& hook : *hooks) {
            signature += hook.first; signature += '\0';
            signature += hook.second; signature += '\0';
        }
    if (!signature.empty()) {
        // Native scripts can inspect these tracked metadata values.
        signature += "type"; signature += '\0';
        signature += info.type_value().value_or(""); signature += '\0';
        signature += "frontmatter"; signature += '\0';
        signature += info.frontmatter_value().value_or(""); signature += '\0';
    }
    return signature;
}

// Keep ordinary builds informative without flooding the terminal on large sites.
constexpr std::size_t detailed_build_output_limit = 10;
constexpr std::size_t summary_path_sample_limit = 5;

// A directory is a Nift project root only where the relevant project state
// exists: BOTH .nift/config.json and .nift/tracked.json. There is no global
// Nift configuration; in particular the historical ~/.nift global config
// directory (config.json with no tracked.json) must never be mistaken for a
// project root by the upward walk.
fs::path find_project_root(fs::path path = fs::current_path()) {
    std::error_code error;
    path = fs::absolute(path, error);
    while (true) {
        if (filesystem::path_exists(path / ".nift/config.json") &&
            filesystem::path_exists(path / ".nift/tracked.json"))
            return path;
        const fs::path parent = path.parent_path();
        if (parent == path) return {};
        path = parent;
    }
}
}

ProjectInfo::ProjectInfo() : watch_(new WatchList) {}
ProjectInfo::~ProjectInfo() { flush_hybrid_refresh_overlay(); delete watch_; }
WatchList& ProjectInfo::watch_list() { return *watch_; }

bool ProjectInfo::info_pack_enabled() const {
    const std::size_t count = partial_tracked_ ? total_tracked_count_ : tracked.size();
    return count >= info_pack_threshold() && config.incremental_mode == "modified";
}

namespace {
void release_mapping_range(void* mapping, std::uint64_t file_size, std::uint64_t offset, std::uint64_t length) {
#ifndef _WIN32
    if (!mapping || file_size == 0 || offset >= file_size || length == 0) return;
    const std::uint64_t end = std::min<std::uint64_t>(file_size, offset + length);
    const std::uint64_t begin_page = (offset + 4095ull) & ~4095ull;
    const std::uint64_t end_page = end & ~4095ull;
    if (end_page > begin_page)
        ::madvise(static_cast<char*>(mapping) + begin_page, static_cast<std::size_t>(end_page - begin_page), MADV_DONTNEED);
#else
    (void)mapping; (void)file_size; (void)offset; (void)length;
#endif
}
}

void ProjectInfo::release_pack_record_range(std::size_t first, std::size_t count) const {
#ifndef _WIN32
    if (!compact_cache_ || !compact_cache_->mapping || count == 0) return;
    const CompactCache& cache = *compact_cache_;
    const std::uint64_t begin = cache.header.records_offset + static_cast<std::uint64_t>(first) * sizeof(CompactCache::Record);
    const std::uint64_t length = static_cast<std::uint64_t>(count) * sizeof(CompactCache::Record);
    release_mapping_range(cache.mapping, cache.size, begin, length);
#else
    (void)first; (void)count;
#endif
}

bool ProjectInfo::packed_metadata_header_for_targets(std::size_t& tracked_count, bool& authoritative) const {
    std::uint64_t header_hash = 0, payload_hash = 0, append_size = 0;
    return packed_metadata_header_identity(tracked_count, authoritative, header_hash, payload_hash, append_size);
}

bool ProjectInfo::packed_metadata_header_identity(std::size_t& tracked_count, bool& authoritative,
                                                  std::uint64_t& header_hash, std::uint64_t& payload_hash,
                                                  std::uint64_t& append_size) const {
    tracked_count = 0;
    authoritative = false;
    header_hash = 0;
    payload_hash = 0;
    append_size = 0;
#ifndef _WIN32
    const fs::path path = root / ".nift/public/page-cache.bin";
    int fd;
    do fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    while (fd < 0 && errno == EINTR);
    if (fd < 0) return false;
    struct stat st{};
    if (::fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) ||
        st.st_size < static_cast<off_t>(sizeof(CompactCache::Header))) { ::close(fd); return false; }
    const std::uint64_t file_size = static_cast<std::uint64_t>(st.st_size);
    CompactCache::Header h{};
    std::size_t header_read = 0;
    while (header_read < sizeof(h)) {
        const ssize_t n = ::pread(fd, reinterpret_cast<char*>(&h) + header_read, sizeof(h) - header_read, static_cast<off_t>(header_read));
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) { ::close(fd); return false; }
        header_read += static_cast<std::size_t>(n);
    }
    ::close(fd);
    const std::uint64_t total = h.total_size;
    if (std::memcmp(h.magic, kCompactMagic, sizeof(kCompactMagic)) != 0 ||
        (h.version != 1 && h.version != kCompactVersion) || h.header_size != sizeof(CompactCache::Header) ||
        h.record_size != sizeof(CompactCache::Record) ||
        (h.reserved & ~(CompactCache::kHeaderAuthoritative | CompactCache::kHeaderGenericSequence)) != 0 ||
        (h.version == 1 && (h.reserved & (CompactCache::kHeaderAuthoritative | CompactCache::kHeaderGenericSequence)) != 0) ||
        total < sizeof(CompactCache::Header) || total > file_size ||
        h.header_hash != CompactCache::header_hash_value(h) ||
        h.tracked_count > (1ull << 27) || h.string_count > (1ull << 28) ||
        h.dep_count > (1ull << 30) || h.list_count > (1ull << 27) || h.list_id_count > (1ull << 30) ||
        h.string_count == 0) return false;
    auto range_ok = [&](std::uint64_t offset, std::uint64_t length) {
        return offset <= total && length <= total - offset;
    };
    if (!range_ok(h.string_offsets_offset, (h.string_count + 1) * sizeof(std::uint32_t)) ||
        !range_ok(h.string_blob_offset, h.string_blob_size) ||
        !range_ok(h.dep_ids_offset, h.dep_count * sizeof(std::uint32_t)) ||
        !range_ok(h.lists_offset, h.list_count * sizeof(CompactCache::List)) ||
        !range_ok(h.list_ids_offset, h.list_id_count * sizeof(std::uint32_t)) ||
        !range_ok(h.records_offset, h.tracked_count * sizeof(CompactCache::Record)) ||
        h.append_offset > total || !range_ok(h.append_offset, h.append_size) ||
        h.append_offset + h.append_size != total) return false;
    tracked_count = static_cast<std::size_t>(h.tracked_count);
    authoritative = (h.reserved & 1u) != 0;
    header_hash = h.header_hash;
    payload_hash = h.payload_hash;
    append_size = h.append_size;
    return true;
#else
    return false;
#endif
}

namespace {
constexpr char kPageCacheWitnessMagic[16] = {'N','I','F','T','P','C','V','A','L','2','\0','\0','\0','\0','\0','\0'};
constexpr std::size_t kPageCacheWitnessSize = 112;
constexpr std::int64_t kPageCacheValidationRaceWindowNs = 2'000'000'000ll;
#ifndef _WIN32
struct PageCacheStatTimes {
    std::int64_t mtime_seconds = 0, ctime_seconds = 0;
    std::uint32_t mtime_nanoseconds = 0, ctime_nanoseconds = 0;
};
PageCacheStatTimes page_cache_stat_times(const struct stat& st) {
    PageCacheStatTimes out;
#if defined(__APPLE__)
    out.mtime_seconds = static_cast<std::int64_t>(st.st_mtimespec.tv_sec);
    out.mtime_nanoseconds = static_cast<std::uint32_t>(st.st_mtimespec.tv_nsec);
    out.ctime_seconds = static_cast<std::int64_t>(st.st_ctimespec.tv_sec);
    out.ctime_nanoseconds = static_cast<std::uint32_t>(st.st_ctimespec.tv_nsec);
#else
    out.mtime_seconds = static_cast<std::int64_t>(st.st_mtim.tv_sec);
    out.mtime_nanoseconds = static_cast<std::uint32_t>(st.st_mtim.tv_nsec);
    out.ctime_seconds = static_cast<std::int64_t>(st.st_ctim.tv_sec);
    out.ctime_nanoseconds = static_cast<std::uint32_t>(st.st_ctim.tv_nsec);
#endif
    return out;
}
std::int64_t page_cache_stat_latest_ns(const struct stat& st) {
    auto to_ns = [](std::int64_t sec, std::uint32_t nsec) {
        return sec * 1000000000ll + static_cast<std::int64_t>(nsec);
    };
    const auto times = page_cache_stat_times(st);
    return std::max(to_ns(times.mtime_seconds, times.mtime_nanoseconds),
                    to_ns(times.ctime_seconds, times.ctime_nanoseconds));
}
std::int64_t page_cache_now_ns() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
}
bool same_page_cache_stat(const struct stat& a, const struct stat& b) {
    const auto at = page_cache_stat_times(a);
    const auto bt = page_cache_stat_times(b);
    return a.st_dev == b.st_dev && a.st_ino == b.st_ino && a.st_size == b.st_size &&
           at.mtime_seconds == bt.mtime_seconds && at.mtime_nanoseconds == bt.mtime_nanoseconds &&
           at.ctime_seconds == bt.ctime_seconds && at.ctime_nanoseconds == bt.ctime_nanoseconds;
}
std::uint64_t page_cache_witness_checksum(const unsigned char* data) {
    return filesystem::hash_bytes_update(filesystem::kHashBytesSeed, data, kPageCacheWitnessSize - 8);
}
bool read_page_cache_witness(const fs::path& root, const struct stat& st,
                             std::uint64_t header_hash, std::uint64_t payload_hash) {
    auto bytes = filesystem::read_file_checked(root / ".nift/public/page-cache-validation.bin");
    if (!bytes || bytes->size() != kPageCacheWitnessSize) return false;
    const auto* b = reinterpret_cast<const unsigned char*>(bytes->data());
    if (std::memcmp(b, kPageCacheWitnessMagic, 16) != 0) return false;
    auto g32 = [&](std::size_t at) { std::uint32_t v = 0; std::memcpy(&v, b + at, 4); return v; };
    auto g64 = [&](std::size_t at) { std::uint64_t v = 0; std::memcpy(&v, b + at, 8); return v; };
    const auto times = page_cache_stat_times(st);
    if (g32(16) != 2 || g64(24) != static_cast<std::uint64_t>(st.st_dev) ||
        g64(32) != static_cast<std::uint64_t>(st.st_ino) ||
        g64(40) != static_cast<std::uint64_t>(st.st_size) ||
        static_cast<std::int64_t>(g64(48)) != times.mtime_seconds ||
        g32(56) != times.mtime_nanoseconds ||
        static_cast<std::int64_t>(g64(64)) != times.ctime_seconds ||
        g32(72) != times.ctime_nanoseconds ||
        g64(80) != header_hash || g64(88) != payload_hash) return false;
    if (g64(104) != page_cache_witness_checksum(b)) return false;
    const std::int64_t validated_at = static_cast<std::int64_t>(g64(96));
    const std::int64_t latest = page_cache_stat_latest_ns(st);
    return validated_at > latest && validated_at - latest > kPageCacheValidationRaceWindowNs;
}
void write_page_cache_witness(const fs::path& root, const struct stat& st,
                              std::uint64_t header_hash, std::uint64_t payload_hash) {
    std::int64_t validated_at = page_cache_now_ns();
    const std::int64_t latest = page_cache_stat_latest_ns(st);
    if (validated_at <= latest || validated_at - latest <= kPageCacheValidationRaceWindowNs) return;
    std::string out(kPageCacheWitnessSize, '\0');
    auto p32 = [&](std::size_t at, std::uint32_t v) { std::memcpy(out.data() + at, &v, 4); };
    auto p64 = [&](std::size_t at, std::uint64_t v) { std::memcpy(out.data() + at, &v, 8); };
    std::memcpy(out.data(), kPageCacheWitnessMagic, 16);
    p32(16, 2);
    p64(24, static_cast<std::uint64_t>(st.st_dev)); p64(32, static_cast<std::uint64_t>(st.st_ino));
    p64(40, static_cast<std::uint64_t>(st.st_size));
    const auto times = page_cache_stat_times(st);
    p64(48, static_cast<std::uint64_t>(times.mtime_seconds));
    p32(56, times.mtime_nanoseconds);
    p64(64, static_cast<std::uint64_t>(times.ctime_seconds));
    p32(72, times.ctime_nanoseconds);
    p64(80, header_hash); p64(88, payload_hash);
    p64(96, static_cast<std::uint64_t>(validated_at));
    p64(104, page_cache_witness_checksum(reinterpret_cast<const unsigned char*>(out.data())));
    (void)filesystem::write_file(root / ".nift/public/page-cache-validation.bin", out);
}
#endif
} // namespace

void ProjectInfo::ensure_info_pack_loaded(bool load_delta) const {
    std::lock_guard<std::mutex> lock(info_pack_mutex_);
    if (info_pack_checked_) return;
    info_pack_checked_ = true;
    const bool pack_stats = [] {
        const char* value = std::getenv("NIFT_PACK_STATS");
        return value && *value && std::string(value) != "0";
    }();
    bool full_index_built = false;
    compact_cache_.reset();
    if (!info_pack_enabled()) return;
    const fs::path path = root / ".nift/public/page-cache.bin";
    auto cache = std::make_shared<CompactCache>();
    std::uint64_t file_size = 0;
#ifndef _WIN32
    int fd;
    do fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    while (fd < 0 && errno == EINTR);
    if (fd < 0) return;
    struct stat st{};
    if (::fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < static_cast<off_t>(sizeof(CompactCache::Header))) { ::close(fd); return; }
    file_size = static_cast<std::uint64_t>(st.st_size);
    CompactCache::Header h{};
    std::size_t header_read = 0;
    while (header_read < sizeof(h)) {
        const ssize_t n = ::pread(fd, reinterpret_cast<char*>(&h) + header_read, sizeof(h) - header_read, static_cast<off_t>(header_read));
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) { ::close(fd); return; }
        header_read += static_cast<std::size_t>(n);
    }
#else
    auto bytes = filesystem::read_file_checked(path);
    if (!bytes || bytes->size() < sizeof(CompactCache::Header)) return;
    cache->fallback = std::move(*bytes);
    file_size = cache->fallback.size();
    CompactCache::Header h{};
    std::memcpy(&h, cache->fallback.data(), sizeof(h));
#endif
    if (std::memcmp(h.magic, kCompactMagic, sizeof(kCompactMagic)) != 0) {
#ifndef _WIN32
        ::close(fd);
#endif
        return;
    }
    const std::uint64_t total = h.total_size;
    if ((h.version != 1 && h.version != kCompactVersion) || h.header_size != sizeof(CompactCache::Header) ||
        h.record_size != sizeof(CompactCache::Record) ||
        (h.reserved & ~(CompactCache::kHeaderAuthoritative | CompactCache::kHeaderGenericSequence)) != 0 ||
        (h.version == 1 && (h.reserved & (CompactCache::kHeaderAuthoritative | CompactCache::kHeaderGenericSequence)) != 0) ||
        total < sizeof(CompactCache::Header) ||
        total > file_size || h.header_hash != CompactCache::header_hash_value(h) ||
        h.tracked_count > (1ull << 27) || h.string_count > (1ull << 28) ||
        h.dep_count > (1ull << 30) || h.list_count > (1ull << 27) || h.list_id_count > (1ull << 30) ||
        h.string_count == 0) {
#ifndef _WIN32
        ::close(fd);
#endif
        return;
    }
    auto range_ok = [&](std::uint64_t offset, std::uint64_t length) {
        return offset <= total && length <= total - offset;
    };
    if (!range_ok(h.string_offsets_offset, (h.string_count + 1) * sizeof(std::uint32_t)) ||
        !range_ok(h.string_blob_offset, h.string_blob_size) ||
        !range_ok(h.dep_ids_offset, h.dep_count * sizeof(std::uint32_t)) ||
        !range_ok(h.lists_offset, h.list_count * sizeof(CompactCache::List)) ||
        !range_ok(h.list_ids_offset, h.list_id_count * sizeof(std::uint32_t)) ||
        !range_ok(h.records_offset, h.tracked_count * sizeof(CompactCache::Record)) ||
        h.append_offset > total || !range_ok(h.append_offset, h.append_size) ||
        h.append_offset + h.append_size != total ||
        (h.string_offsets_offset % alignof(std::uint32_t)) != 0 ||
        (h.dep_ids_offset % alignof(std::uint32_t)) != 0 ||
        (h.lists_offset % alignof(CompactCache::List)) != 0 ||
        (h.list_ids_offset % alignof(std::uint32_t)) != 0 ||
        (h.records_offset % alignof(CompactCache::Record)) != 0) {
#ifndef _WIN32
        ::close(fd);
#endif
        return;
    }
    bool witness_valid = false;
#ifndef _WIN32
    // Validate the payload through a bounded read buffer. A small stat-bound
    // witness records a completed validation once the cache has settled, so
    // repeated no-op invocations avoid re-reading the entire large payload.
    // Any size/timestamp/ctime/inode change (including timestamp-preserving
    // edits) invalidates the witness and forces the full checksum again.
    witness_valid = read_page_cache_witness(root, st, h.header_hash, h.payload_hash);
    if (!witness_valid) {
        std::uint64_t payload_hash = 0;
        {
            bool ok = true;
            CompactCache::PayloadHasher v2;
            std::uint64_t v1 = filesystem::kHashBytesSeed;
            std::vector<char> buffer(1u << 20);
            std::uint64_t remaining = total - sizeof(CompactCache::Header);
            std::uint64_t offset = sizeof(CompactCache::Header);
            while (remaining) {
                const std::size_t wanted = static_cast<std::size_t>(std::min<std::uint64_t>(remaining, buffer.size()));
                std::size_t got = 0;
                while (got < wanted) {
                    const ssize_t n = ::pread(fd, buffer.data() + got, wanted - got, static_cast<off_t>(offset + got));
                    if (n < 0 && errno == EINTR) continue;
                    if (n <= 0) { ok = false; break; }
                    got += static_cast<std::size_t>(n);
                }
                if (!ok) break;
                if (h.version == 1) v1 = filesystem::hash_bytes_update(v1, buffer.data(), got);
                else v2.update(buffer.data(), got);
                offset += got;
                remaining -= got;
            }
            if (!ok) { ::close(fd); return; }
            payload_hash = h.version == 1 ? v1 : v2.finish();
        }
        if (payload_hash != h.payload_hash) { ::close(fd); return; }
        struct stat after_hash{};
        if (::fstat(fd, &after_hash) != 0 || !same_page_cache_stat(st, after_hash)) { ::close(fd); return; }
    } else {
        struct stat after_witness{};
        if (::fstat(fd, &after_witness) != 0 || !same_page_cache_stat(st, after_witness)) { ::close(fd); return; }
    }
    void* mapped = ::mmap(nullptr, static_cast<std::size_t>(file_size), PROT_READ, MAP_PRIVATE, fd, 0);
    ::close(fd);
    if (mapped == MAP_FAILED) return;
    cache->mapping = mapped; cache->data = static_cast<const char*>(mapped); cache->size = static_cast<std::size_t>(file_size);
#else
    const std::uint64_t payload_hash = h.version == 1
        ? filesystem::hash_bytes_update(filesystem::kHashBytesSeed,
              cache->fallback.data() + sizeof(CompactCache::Header), static_cast<std::size_t>(total - sizeof(CompactCache::Header)))
        : CompactCache::payload_hash_value(cache->fallback.data() + sizeof(CompactCache::Header), static_cast<std::size_t>(total - sizeof(CompactCache::Header)));
    if (payload_hash != h.payload_hash) return;
    cache->data = cache->fallback.data(); cache->size = cache->fallback.size();
#endif
    cache->header = h;
    cache->string_offsets = reinterpret_cast<const std::uint32_t*>(cache->data + h.string_offsets_offset);
    cache->string_blob = cache->data + h.string_blob_offset;
    cache->dep_ids = reinterpret_cast<const std::uint32_t*>(cache->data + h.dep_ids_offset);
    cache->lists = reinterpret_cast<const CompactCache::List*>(cache->data + h.lists_offset);
    cache->list_ids = reinterpret_cast<const std::uint32_t*>(cache->data + h.list_ids_offset);
    cache->records = reinterpret_cast<const CompactCache::Record*>(cache->data + h.records_offset);
    cache->append = cache->data + h.append_offset;
    cache->authoritative = (h.reserved & CompactCache::kHeaderAuthoritative) != 0;
    // A stat-bound witness is written only after these structural checks and
    // the payload checksum both succeed, so a matching witness proves the
    // identical bytes already passed them. Invalid/corrupt/unsettled caches
    // still run the complete checks before any witness is recorded.
    if (!witness_valid) {
        if (cache->string_offsets[0] != 0 || cache->string_offsets[h.string_count] != h.string_blob_size) return;
        for (std::uint64_t i = 0; i < h.string_count; ++i) {
            if (cache->string_offsets[i] > cache->string_offsets[i + 1] || cache->string_offsets[i + 1] > h.string_blob_size) return;
            if ((i & 65535u) == 65535u) release_mapping_range(cache->mapping, cache->size, h.string_offsets_offset, (i + 1) * sizeof(std::uint32_t));
        }
        for (std::uint64_t i = 0; i < h.dep_count; ++i) {
            if (cache->dep_ids[i] >= h.string_count) return;
            if ((i & 65535u) == 65535u) release_mapping_range(cache->mapping, cache->size, h.dep_ids_offset, (i + 1) * sizeof(std::uint32_t));
        }
        for (std::uint64_t i = 0; i < h.list_count; ++i) {
            if (cache->lists[i].offset > h.list_id_count || cache->lists[i].count > h.list_id_count - cache->lists[i].offset) return;
        }
        for (std::uint64_t i = 0; i < h.list_id_count; ++i) {
            if (cache->list_ids[i] >= h.string_count) return;
            if ((i & 65535u) == 65535u) release_mapping_range(cache->mapping, cache->size, h.list_ids_offset, (i + 1) * sizeof(std::uint32_t));
        }
        std::vector<unsigned char> name_ids_seen;
        if (h.tracked_count && h.string_count <= (1ull << 28)) name_ids_seen.assign(static_cast<std::size_t>((h.string_count + 7) / 8), 0);
        for (std::uint64_t i = 0; i < h.tracked_count; ++i) {
            const auto& rec = cache->records[i];
            if ((rec.flags & ~(CompactCache::kComplex | CompactCache::kGenericHash)) != 0 ||
                rec.name_id >= h.string_count || rec.reqs_list >= h.list_count || rec.absent_list >= h.list_count) return;
            if (rec.deps_offset > h.dep_count || rec.deps_count > h.dep_count - rec.deps_offset) return;
            if (rec.mtime_nanoseconds >= 1000000000u || rec.reserved != 0 || rec.reserved2 != 0) return;
            if (!name_ids_seen.empty()) {
                const std::uint64_t byte = rec.name_id >> 3;
                const unsigned char bit = static_cast<unsigned char>(1u << (rec.name_id & 7u));
                if (name_ids_seen[static_cast<std::size_t>(byte)] & bit) return;
                name_ids_seen[static_cast<std::size_t>(byte)] |= bit;
            }
            if ((i & 65535u) == 65535u)
                release_mapping_range(cache->mapping, cache->size, h.records_offset, (i + 1) * sizeof(CompactCache::Record));
        }
    }
    std::size_t append_pos = 0;
    while (append_pos < h.append_size) {
        RawRecordHeader raw_header{};
        const char* name = nullptr; const char* deps = nullptr; const char* reqs = nullptr; const char* absent = nullptr;
        if (!compact_parse_raw_header(cache->append, static_cast<std::size_t>(h.append_size), append_pos, raw_header, name, deps, reqs, absent)) return;
        CompactCache::RawEntry entry;
        entry.name = name; entry.name_length = raw_header.name_length;
        entry.tracked_hash = raw_header.tracked_hash; entry.hooks_hash = raw_header.hooks_hash;
        entry.mtime_seconds = raw_header.mtime_seconds; entry.mtime_nanoseconds = raw_header.mtime_nanoseconds;
        entry.info_size = raw_header.info_size; entry.flags = raw_header.flags;
        entry.dep_count = raw_header.dep_count; entry.req_count = raw_header.req_count; entry.absent_count = raw_header.absent_count;
        entry.deps = deps; entry.reqs = reqs; entry.absent = absent;
        cache->append_entries[std::string_view(name, raw_header.name_length)] = entry;
    }
    if (append_pos != h.append_size) return;
#ifndef _WIN32
    if (!witness_valid) write_page_cache_witness(root, st, h.header_hash, h.payload_hash);
#endif
    cache->aligned = !authoritative_fast_loaded_ && h.sequence_hash == compact_sequence_hash(
        tracked, (h.reserved & CompactCache::kHeaderGenericSequence) != 0);
    if (!authoritative_fast_loaded_ && !cache->aligned) {
        full_index_built = true;
        std::size_t capacity = 1;
        while (capacity < static_cast<std::size_t>(h.tracked_count) * 2) capacity <<= 1;
        if (capacity > (1ull << 30)) return;
        cache->by_name_table.assign(capacity, static_cast<std::uint32_t>(-1));
        cache->by_name_mask = capacity - 1;
        for (std::uint64_t i = 0; i < h.tracked_count; ++i) {
            const auto name = cache->string(cache->records[i].name_id);
            std::uint64_t hash = 1469598103934665603ull;
            for (const unsigned char c : name) { hash ^= c; hash *= 1099511628211ull; }
            std::size_t pos = static_cast<std::size_t>(hash) & cache->by_name_mask;
            while (cache->by_name_table[pos] != static_cast<std::uint32_t>(-1)) {
                if (cache->string(cache->records[cache->by_name_table[pos]].name_id) == name) return;
                pos = (pos + 1) & cache->by_name_mask;
            }
            cache->by_name_table[pos] = static_cast<std::uint32_t>(i);
        }
    }
    compact_cache_ = std::move(cache);
    if (load_delta) load_pack_delta_entries(); else compact_delta_clean_ = true;
    if (pack_stats) {
        std::fprintf(stderr, "NIFT_PACK_STATS loaded=1 tracked_count=%llu full_index=%d\n",
                     static_cast<unsigned long long>(compact_cache_->header.tracked_count),
                     full_index_built ? 1 : 0);
    }
}

void ProjectInfo::load_pack_delta_entries() const {
    if (!compact_cache_) return;
    CompactCache& cache = *compact_cache_.get();
    compact_delta_clean_ = true;
    std::error_code delta_ec;
    const fs::path delta_path = pack_delta_path(root);
    if (!fs::exists(delta_path, delta_ec) || delta_ec) return;
    std::error_code size_ec;
    const std::uint64_t file_size = static_cast<std::uint64_t>(fs::file_size(delta_path, size_ec));
    if (size_ec || file_size < kPackDeltaHeaderSize) { compact_delta_clean_ = false; return; }
    const char* data = nullptr;
    std::size_t data_size = 0;
#ifndef _WIN32
    const int fd = ::open(delta_path.string().c_str(), O_RDONLY);
    if (fd < 0) { compact_delta_clean_ = false; return; }
    struct stat before{};
    if (::fstat(fd, &before) != 0 || static_cast<std::uint64_t>(before.st_size) != file_size) {
        ::close(fd); compact_delta_clean_ = false; return;
    }
    unsigned char header[kPackDeltaHeaderSize]{};
    std::size_t header_read = 0;
    while (header_read < sizeof(header)) {
        const ssize_t n = ::read(fd, header + header_read, sizeof(header) - header_read);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) { ::close(fd); compact_delta_clean_ = false; return; }
        header_read += static_cast<std::size_t>(n);
    }
    void* mapped = ::mmap(nullptr, static_cast<std::size_t>(file_size), PROT_READ, MAP_PRIVATE, fd, 0);
    ::close(fd);
    if (mapped == MAP_FAILED) { compact_delta_clean_ = false; return; }
    data = static_cast<const char*>(mapped);
    data_size = static_cast<std::size_t>(file_size);
    cache.delta_mapping = mapped;
    cache.delta_size = data_size;
#else
    auto bytes = filesystem::read_file_checked(delta_path);
    if (!bytes || bytes->size() != file_size) { compact_delta_clean_ = false; return; }
    cache.delta_fallback = std::move(*bytes);
    data = cache.delta_fallback.data();
    data_size = cache.delta_fallback.size();
#endif
    if (data_size < kPackDeltaHeaderSize || std::memcmp(data, kPackDeltaMagic, 16) != 0) {
        compact_delta_clean_ = false; return;
    }
    const unsigned char* header_ptr = reinterpret_cast<const unsigned char*>(data);
    std::uint64_t stored_header_hash = 0;
    std::memcpy(&stored_header_hash, header_ptr + 48, 8);
    if (stored_header_hash != pack_delta_header_hash(header_ptr)) { compact_delta_clean_ = false; return; }
    std::uint64_t base_total = 0, base_hash = 0, valid_size = 0, entry_count = 0;
    std::memcpy(&base_total, header_ptr + 16, 8);
    std::memcpy(&base_hash, header_ptr + 24, 8);
    std::memcpy(&valid_size, header_ptr + 32, 8);
    std::memcpy(&entry_count, header_ptr + 40, 8);
    if (base_total != cache.header.total_size || base_hash != cache.header.payload_hash ||
        valid_size < kPackDeltaHeaderSize || valid_size > file_size) {
        compact_delta_clean_ = false; return;
    }
    if (valid_size != file_size) compact_delta_clean_ = false;
    std::size_t pos = kPackDeltaHeaderSize;
    const std::size_t limit = static_cast<std::size_t>(valid_size);
    std::uint64_t parsed = 0;
    while (pos < limit) {
        if (pos + 12 > limit) { compact_delta_clean_ = false; break; }
        std::uint32_t length = 0; std::uint64_t checksum = 0;
        std::memcpy(&length, data + pos, 4);
        std::memcpy(&checksum, data + pos + 4, 8);
        pos += 12;
        if (length > (1u << 24) || length > limit - pos) { compact_delta_clean_ = false; break; }
        if (filesystem::hash_bytes_update(filesystem::kHashBytesSeed, data + pos, length) != checksum) {
            compact_delta_clean_ = false; break;
        }
        RawRecordHeader raw_header{};
        const char* name = nullptr; const char* deps = nullptr; const char* reqs = nullptr; const char* absent = nullptr;
        std::size_t raw_pos = 0;
        if (!compact_parse_raw_header(data + pos, length, raw_pos, raw_header, name, deps, reqs, absent) ||
            raw_pos != length) {
            compact_delta_clean_ = false; break;
        }
        CompactCache::RawEntry entry;
        entry.name = name; entry.name_length = raw_header.name_length;
        entry.tracked_hash = raw_header.tracked_hash; entry.hooks_hash = raw_header.hooks_hash;
        entry.mtime_seconds = raw_header.mtime_seconds; entry.mtime_nanoseconds = raw_header.mtime_nanoseconds;
        entry.info_size = raw_header.info_size; entry.flags = raw_header.flags;
        entry.dep_count = raw_header.dep_count; entry.req_count = raw_header.req_count; entry.absent_count = raw_header.absent_count;
        entry.deps = deps; entry.reqs = reqs; entry.absent = absent;
        cache.append_entries[std::string_view(name, raw_header.name_length)] = entry;
        pos += length;
        ++parsed;
    }
    if (pos != limit || parsed != entry_count) compact_delta_clean_ = false;
}

void ProjectInfo::reset_info_pack() const {
    std::lock_guard<std::mutex> lock(info_pack_mutex_);
    compact_cache_.reset();
    compact_delta_clean_ = true;
    info_pack_checked_ = false;
}


bool ProjectInfo::merge_pack_shards(bool replace_all, bool allow_missing_placeholders, bool skip_delta_compaction) {
    std::vector<std::string> shards;
    {
        std::lock_guard<std::mutex> lock(pack_shards_mutex_);
        shards.swap(pack_shard_paths_);
    }
    if (shards.empty()) return true;
    const fs::path dir = root / ".nift/public";
    const fs::path db_path = dir / "page-cache.bin";
    auto cleanup = [&] {
        for (const auto& shard_path : shards) { std::error_code ec; fs::remove(shard_path, ec); }
        reset_info_pack();
    };
    if (!info_pack_enabled()) { cleanup(); return true; }
    mem_stat("merge_shards:enter");
    const std::string db_path_native = db_path.string();
    auto validate_shard = [](const std::string& buffer) -> bool {
        std::size_t pos = 0;
        while (pos < buffer.size()) {
            RawRecordHeader raw{};
            const char* name = nullptr; const char* deps = nullptr; const char* reqs = nullptr; const char* absent = nullptr;
            if (!compact_parse_raw_header(buffer.data(), buffer.size(), pos, raw, name, deps, reqs, absent)) return false;
        }
        return pos == buffer.size();
    };
    auto collect_shard_payloads = [&](std::vector<std::string>& payloads) -> bool {
        for (const auto& shard_path : shards) {
            auto bytes = filesystem::read_file_checked(shard_path);
            if (!bytes || !validate_shard(*bytes)) return false;
            const std::string& buffer = *bytes;
            std::size_t pos = 0;
            while (pos < buffer.size()) {
                const std::size_t begin = pos;
                RawRecordHeader raw{};
                const char* name = nullptr; const char* deps = nullptr; const char* reqs = nullptr; const char* absent = nullptr;
                if (!compact_parse_raw_header(buffer.data(), buffer.size(), pos, raw, name, deps, reqs, absent)) return false;
                payloads.emplace_back(buffer.data() + begin, pos - begin);
            }
        }
        return true;
    };
    if (partial_tracked_ || !replace_all) {
        std::vector<std::string> payloads;
        const bool valid = collect_shard_payloads(payloads);
        cleanup();
        if (!valid) return false;
        return append_pack_delta_entries(root, payloads, !skip_delta_compaction);
    }
    if (tracked.size() > (1ull << 27)) { cleanup(); return false; }
    // Flat tracked-name lookup (index only; no duplicated string keys).
    std::size_t name_capacity = 1;
    while (name_capacity < tracked.size() * 2) name_capacity <<= 1;
    if (name_capacity > (1ull << 31)) { cleanup(); return false; }
    std::vector<std::uint32_t> name_table(name_capacity, static_cast<std::uint32_t>(-1));
    const std::size_t name_mask = name_capacity - 1;
    auto hash_name = [](std::string_view value) {
        std::uint64_t h = 1469598103934665603ull;
        for (const unsigned char c : value) { h ^= c; h *= 1099511628211ull; }
        return h;
    };
    for (std::size_t i = 0; i < tracked.size(); ++i) {
        std::size_t pos = static_cast<std::size_t>(hash_name(tracked[i].name)) & name_mask;
        while (name_table[pos] != static_cast<std::uint32_t>(-1)) pos = (pos + 1) & name_mask;
        name_table[pos] = static_cast<std::uint32_t>(i);
    }
    auto find_tracked = [&](std::string_view name, std::uint32_t& index) -> bool {
        std::size_t pos = static_cast<std::size_t>(hash_name(name)) & name_mask;
        while (name_table[pos] != static_cast<std::uint32_t>(-1)) {
            const std::uint32_t candidate = name_table[pos];
            if (std::string_view(tracked[candidate].name) == name) { index = candidate; return true; }
            pos = (pos + 1) & name_mask;
        }
        return false;
    };
    std::vector<CompactCache::Record> records(tracked.size());
    std::vector<unsigned char> seen(tracked.size(), 0);
    std::vector<std::uint32_t> dep_ids;
    std::vector<CompactCache::List> lists;
    std::vector<std::uint32_t> list_ids;
    std::unordered_map<std::string, std::uint32_t> list_index;
    std::string string_blob;
    if (tracked.size() <= (1u << 24)) string_blob.reserve(tracked.size() * 24);
    std::vector<std::uint32_t> string_offsets;
    string_offsets.reserve(tracked.size() + 64);
    string_offsets.push_back(0);
    bool ok = true;
    // Offset-based interning: keys never hold pointers into string_blob, so a
    // reallocation cannot leave dangling string_views. Names are unique and
    // appended directly; only dependency/requirement/absent strings intern.
    std::vector<std::uint32_t> intern_table;
    std::vector<std::uint32_t> intern_ids;
    auto rehash_intern = [&](std::size_t next_capacity) {
        intern_table.assign(next_capacity, static_cast<std::uint32_t>(-1));
        for (const std::uint32_t id : intern_ids) {
            const std::uint32_t begin = string_offsets[id];
            const std::uint32_t end = string_offsets[id + 1];
            std::string_view value(string_blob.data() + begin, end - begin);
            std::size_t pos = static_cast<std::size_t>(hash_name(value)) & (next_capacity - 1);
            while (intern_table[pos] != static_cast<std::uint32_t>(-1)) pos = (pos + 1) & (next_capacity - 1);
            intern_table[pos] = id;
        }
    };
    auto intern = [&](std::string_view value) -> std::uint32_t {
        if (value.size() > (1u << 20)) { ok = false; return 0; }
        if (intern_table.empty()) rehash_intern(1024);
        if ((intern_ids.size() + 1) * 10 >= intern_table.size() * 7) rehash_intern(intern_table.size() * 2);
        const std::size_t mask = intern_table.size() - 1;
        std::size_t pos = static_cast<std::size_t>(hash_name(value)) & mask;
        while (intern_table[pos] != static_cast<std::uint32_t>(-1)) {
            const std::uint32_t id = intern_table[pos];
            const std::uint32_t begin = string_offsets[id];
            const std::uint32_t end = string_offsets[id + 1];
            if (end - begin == value.size() && std::memcmp(string_blob.data() + begin, value.data(), value.size()) == 0) return id;
            pos = (pos + 1) & mask;
        }
        if (string_blob.size() + value.size() > static_cast<std::size_t>(std::numeric_limits<std::uint32_t>::max())) { ok = false; return 0; }
        const std::uint32_t id = static_cast<std::uint32_t>(string_offsets.size() - 1);
        string_blob.append(value.data(), value.size());
        string_offsets.push_back(static_cast<std::uint32_t>(string_blob.size()));
        intern_table[pos] = id;
        intern_ids.push_back(id);
        return id;
    };
    auto append_name = [&](std::string_view value) -> std::uint32_t {
        if (string_blob.size() + value.size() > static_cast<std::size_t>(std::numeric_limits<std::uint32_t>::max())) { ok = false; return 0; }
        const std::uint32_t id = static_cast<std::uint32_t>(string_offsets.size() - 1);
        string_blob.append(value.data(), value.size());
        string_offsets.push_back(static_cast<std::uint32_t>(string_blob.size()));
        return id;
    };
    auto intern_list = [&](const std::vector<std::uint32_t>& ids) -> std::uint32_t {
        std::string key;
        if (!ids.empty()) key.assign(reinterpret_cast<const char*>(ids.data()), ids.size() * sizeof(std::uint32_t));
        const auto found = list_index.find(key);
        if (found != list_index.end()) return found->second;
        if (lists.size() > (1ull << 27) || list_ids.size() + ids.size() > (1ull << 30)) { ok = false; return 0; }
        const std::uint32_t index = static_cast<std::uint32_t>(lists.size());
        lists.push_back({static_cast<std::uint32_t>(list_ids.size()), static_cast<std::uint32_t>(ids.size())});
        list_ids.insert(list_ids.end(), ids.begin(), ids.end());
        list_index.emplace(std::move(key), index);
        return index;
    };
    intern_list({});
    for (const auto& shard_path : shards) {
        if (!ok) break;
        auto bytes = filesystem::read_file_checked(shard_path);
        if (!bytes || !validate_shard(*bytes)) { ok = false; break; }
        const std::string& buffer = *bytes;
        std::size_t pos = 0;
        while (pos < buffer.size() && ok) {
            RawRecordHeader raw{};
            const char* name = nullptr; const char* deps = nullptr; const char* reqs = nullptr; const char* absent = nullptr;
            if (!compact_parse_raw_header(buffer.data(), buffer.size(), pos, raw, name, deps, reqs, absent)) { ok = false; break; }
            const std::string_view name_view(name, raw.name_length);
            std::uint32_t index = 0;
            if (!find_tracked(name_view, index)) { ok = false; break; }
            if (seen[index]) { ok = false; break; }
            seen[index] = 1;
            auto& rec = records[index];
            rec.name_id = append_name(name_view);
            rec.mtime_seconds = raw.mtime_seconds;
            rec.mtime_nanoseconds = raw.mtime_nanoseconds;
            rec.info_size = raw.info_size;
            rec.flags = static_cast<std::uint16_t>(raw.flags);
            if (raw.flags & CompactCache::kComplex) {
                const auto empty_list = intern_list(std::vector<std::uint32_t>{});
                rec.reqs_list = empty_list;
                rec.absent_list = empty_list;
                if (!ok) break;
                continue;
            }
            rec.tracked_hash = raw.tracked_hash;
            rec.hooks_hash = raw.hooks_hash;
            if (raw.dep_count > 65535) { ok = false; break; }
            auto collect_ids = [&](const char* p, std::uint32_t count, std::vector<std::uint32_t>& out) {
                out.clear(); out.reserve(count);
                for (std::uint32_t i = 0; i < count; ++i) {
                    std::uint32_t len = 0; std::memcpy(&len, p, 4); p += 4;
                    out.push_back(intern(std::string_view(p, len)));
                    p += len;
                }
            };
            std::vector<std::uint32_t> ids;
            collect_ids(deps, raw.dep_count, ids);
            if (!ok) break;
            if (dep_ids.size() + ids.size() > (1ull << 30)) { ok = false; break; }
            rec.deps_offset = static_cast<std::uint32_t>(dep_ids.size());
            rec.deps_count = static_cast<std::uint16_t>(ids.size());
            dep_ids.insert(dep_ids.end(), ids.begin(), ids.end());
            collect_ids(reqs, raw.req_count, ids);
            rec.reqs_list = intern_list(ids);
            if (!ok) break;
            collect_ids(absent, raw.absent_count, ids);
            rec.absent_list = intern_list(ids);
            rec.pagination_pages = 0;
            if (!ok) break;
        }
        if (pos != buffer.size()) ok = false;
    }
    if (ok) {
        const std::uint32_t empty_list = intern_list(std::vector<std::uint32_t>{});
        for (std::size_t i = 0; i < seen.size(); ++i) {
            if (seen[i]) continue;
            if (!allow_missing_placeholders) { ok = false; break; }
            // Graceful cancellation of an initial authoritative build: the
            // completed pages keep their real records; pending pages get a
            // complex placeholder with no .info.json, so the next build treats
            // exactly those pages as needing a rebuild.
            auto& rec = records[i];
            rec.name_id = append_name(tracked[i].name);
            rec.flags = CompactCache::kComplex;
            rec.reqs_list = empty_list;
            rec.absent_list = empty_list;
            if (!ok) break;
        }
    }
    if (!ok) { cleanup(); return false; }
    CompactCache::Header header{};
    std::memcpy(header.magic, kCompactMagic, sizeof(kCompactMagic));
    header.version = kCompactVersion;
    header.header_size = sizeof(header);
    header.record_size = sizeof(CompactCache::Record);
    header.reserved = CompactCache::kHeaderGenericSequence |
        (authoritative_metadata_ ? CompactCache::kHeaderAuthoritative : 0u);
    header.sequence_hash = compact_sequence_hash(tracked, true);
    header.tracked_count = tracked.size();
    header.string_count = string_offsets.size() - 1;
    header.dep_count = dep_ids.size();
    header.list_count = lists.size();
    header.list_id_count = list_ids.size();
    auto align8 = [](std::uint64_t value) { return (value + 7) & ~std::uint64_t(7); };
    std::uint64_t cursor = align8(sizeof(header));
    header.string_offsets_offset = cursor; cursor += (header.string_count + 1) * sizeof(std::uint32_t);
    cursor = align8(cursor);
    header.string_blob_offset = cursor; cursor += header.string_blob_size = string_blob.size();
    cursor = align8(cursor);
    header.dep_ids_offset = cursor; cursor += header.dep_count * sizeof(std::uint32_t);
    cursor = align8(cursor);
    header.lists_offset = cursor; cursor += header.list_count * sizeof(CompactCache::List);
    cursor = align8(cursor);
    header.list_ids_offset = cursor; cursor += header.list_id_count * sizeof(std::uint32_t);
    cursor = align8(cursor);
    header.records_offset = cursor; cursor += header.tracked_count * sizeof(CompactCache::Record);
    cursor = align8(cursor);
    header.append_offset = cursor;
    header.append_size = 0;
    header.total_size = cursor;
    header.payload_hash = 0;
    header.header_hash = 0;
    const fs::path temp_path = dir / ".page-cache.bin.tmp";
    const std::string temp_path_native = temp_path.string();
    std::FILE* out = std::fopen(temp_path_native.c_str(), "wb");
    if (!out) { cleanup(); return false; }
    std::setvbuf(out, nullptr, _IOFBF, 1 << 20);
    // Compute the payload hash while writing: the sections are emitted in
    // ascending offsets, so alignment gaps and trailing padding are fed as
    // zeros exactly as the reader hashes them. This removes the second full
    // read of a large new cache from every full build.
    CompactCache::PayloadHasher payload_hasher;
    std::uint64_t payload_cursor = sizeof(CompactCache::Header);
    static constexpr char zero_padding[8] = {};
    auto feed_zero_gap = [&](std::uint64_t target) {
        while (payload_cursor < target) {
            const std::uint64_t chunk = std::min<std::uint64_t>(8, target - payload_cursor);
            payload_hasher.update(zero_padding, static_cast<std::size_t>(chunk));
            payload_cursor += chunk;
        }
    };
    bool payload_ok = true;
    auto write_at = [&](std::uint64_t offset, const void* data, std::size_t length) -> bool {
        const bool payload = offset >= sizeof(CompactCache::Header);
        if (payload) {
            if (!payload_ok || offset < payload_cursor) { payload_ok = false; return false; }
            feed_zero_gap(offset);
        }
        const bool wrote = offset == static_cast<std::uint64_t>(std::ftell(out))
            ? (length == 0 || std::fwrite(data, 1, length, out) == length)
            : (std::fseek(out, static_cast<long>(offset), SEEK_SET) == 0 &&
               (length == 0 || std::fwrite(data, 1, length, out) == length));
        if (wrote && payload) {
            if (length) payload_hasher.update(static_cast<const char*>(data), length);
            payload_cursor = offset + length;
        }
        return wrote;
    };
    bool write_ok = write_at(0, &header, sizeof(header)) &&
                    write_at(header.string_offsets_offset, string_offsets.data(), string_offsets.size() * sizeof(std::uint32_t)) &&
                    write_at(header.string_blob_offset, string_blob.data(), string_blob.size()) &&
                    write_at(header.dep_ids_offset, dep_ids.data(), dep_ids.size() * sizeof(std::uint32_t)) &&
                    write_at(header.lists_offset, lists.data(), lists.size() * sizeof(CompactCache::List)) &&
                    write_at(header.list_ids_offset, list_ids.data(), list_ids.size() * sizeof(std::uint32_t)) &&
                    write_at(header.records_offset, records.data(), records.size() * sizeof(CompactCache::Record));
    if (write_ok && header.total_size > static_cast<std::uint64_t>(std::ftell(out)))
        write_ok = std::fseek(out, static_cast<long>(header.total_size - 1), SEEK_SET) == 0 && std::fputc(0, out) != EOF;
    if (write_ok && payload_ok && payload_cursor <= header.total_size) {
        feed_zero_gap(header.total_size);
        if (payload_cursor != header.total_size) write_ok = false;
    } else write_ok = false;
    if (std::fclose(out) != 0) write_ok = false;
    if (write_ok) {
        header.payload_hash = payload_hasher.finish();
        header.header_hash = CompactCache::header_hash_value(header);
        std::FILE* header_out = std::fopen(temp_path_native.c_str(), "r+b");
        if (!header_out) write_ok = false;
        else {
            if (std::fwrite(&header, sizeof(header), 1, header_out) != 1) write_ok = false;
            if (std::fclose(header_out) != 0) write_ok = false;
        }
    }
    if (write_ok) {
        std::error_code ec;
        fs::rename(temp_path, db_path, ec);
        if (ec) { fs::remove(temp_path, ec); write_ok = false; }
        else fs::remove(pack_delta_path(root), ec);
    } else {
        std::error_code ec; fs::remove(temp_path, ec);
    }
    cleanup();
    mem_stat("merge_shards:done");
    return write_ok;
}

bool ProjectInfo::fold_authoritative_delta() {
    if (!authoritative_metadata_ || !info_pack_enabled() || partial_tracked_) return false;
    const fs::path delta_path = pack_delta_path(root);
    std::error_code delta_ec;
    if (!fs::exists(delta_path, delta_ec) || delta_ec) return true;
    // Load only the base compact cache. The delta overlay is streamed twice
    // below (validate/latest offsets, then copy the winning raw records), so
    // the fold never retains an all-pages delta payload copy or overlay map.
    reset_info_pack();
    ensure_info_pack_loaded(false);
    if (!compact_cache_ || !compact_cache_->authoritative) return false;
    const CompactCache& cc = *compact_cache_;
    if (!cc.aligned || cc.header.tracked_count != tracked.size()) return false;
    std::unordered_map<std::string_view, std::size_t> tracked_index;
    tracked_index.reserve(tracked.size() * 2 + 1);
    for (std::size_t i = 0; i < tracked.size(); ++i) tracked_index.emplace(std::string_view(tracked[i].name), i);
    std::error_code size_ec;
    const std::uint64_t file_size = static_cast<std::uint64_t>(fs::file_size(delta_path, size_ec));
    if (size_ec || file_size < kPackDeltaHeaderSize) { reset_info_pack(); return false; }
    std::FILE* delta = std::fopen(delta_path.string().c_str(), "rb");
    if (!delta) { reset_info_pack(); return false; }
    auto close_delta = [&]() {
        if (delta) { std::fclose(delta); delta = nullptr; }
    };
    unsigned char header[kPackDeltaHeaderSize]{};
    if (std::fread(header, 1, sizeof(header), delta) != sizeof(header) ||
        std::memcmp(header, kPackDeltaMagic, 16) != 0) {
        close_delta(); reset_info_pack(); return false;
    }
    std::uint64_t stored_header_hash = 0;
    std::memcpy(&stored_header_hash, header + 48, 8);
    if (stored_header_hash != pack_delta_header_hash(header)) {
        close_delta(); reset_info_pack(); return false;
    }
    std::uint64_t base_total = 0, base_hash = 0, valid_size = 0, entry_count = 0;
    std::memcpy(&base_total, header + 16, 8);
    std::memcpy(&base_hash, header + 24, 8);
    std::memcpy(&valid_size, header + 32, 8);
    std::memcpy(&entry_count, header + 40, 8);
    if (base_total != cc.header.total_size || base_hash != cc.header.payload_hash ||
        valid_size != file_size || valid_size < kPackDeltaHeaderSize) {
        close_delta(); reset_info_pack(); return false;
    }
    std::vector<std::uint64_t> latest_entry(tracked.size(), std::numeric_limits<std::uint64_t>::max());
    std::vector<unsigned char> payload;
    std::uint64_t pos = kPackDeltaHeaderSize, parsed = 0;
    bool valid = true;
    while (valid && pos < valid_size) {
        if (pos + 12 > valid_size) { valid = false; break; }
        const std::uint64_t entry_start = pos;
        unsigned char entry_header[12]{};
        if (std::fread(entry_header, 1, 12, delta) != 12) { valid = false; break; }
        std::uint32_t length = 0; std::uint64_t checksum = 0;
        std::memcpy(&length, entry_header, 4);
        std::memcpy(&checksum, entry_header + 4, 8);
        if (length > (1u << 24) || length > valid_size - pos - 12) { valid = false; break; }
        payload.resize(length);
        if (length != 0 && std::fread(payload.data(), 1, length, delta) != length) { valid = false; break; }
        if (filesystem::hash_bytes_update(filesystem::kHashBytesSeed, payload.data(), length) != checksum) {
            valid = false; break;
        }
        RawRecordHeader raw_header{};
        const char* name = nullptr; const char* deps = nullptr; const char* reqs = nullptr; const char* absent = nullptr;
        std::size_t raw_pos = 0;
        if (!compact_parse_raw_header(reinterpret_cast<const char*>(payload.data()), length, raw_pos,
                                      raw_header, name, deps, reqs, absent) || raw_pos != length) {
            valid = false; break;
        }
        const auto found = tracked_index.find(std::string_view(name, raw_header.name_length));
        if (found != tracked_index.end()) latest_entry[found->second] = entry_start;
        pos += 12 + length;
        ++parsed;
    }
    if (!valid || pos != valid_size || parsed != entry_count) {
        close_delta(); reset_info_pack(); return false;
    }
    const fs::path dir = root / ".nift/public";
    const unsigned long long fold_pid = static_cast<unsigned long long>(
#ifdef _WIN32
        ::_getpid()
#else
        ::getpid()
#endif
    );
    std::vector<fs::path> shard_paths;
    std::size_t shard_index = 0;
    std::size_t shard_records = 0;
    std::FILE* out = nullptr;
    auto current_shard_path = [&]() {
        return dir / (".fold-shard-" + std::to_string(fold_pid) + "-" + std::to_string(shard_index) + ".tmp");
    };
    auto open_shard = [&]() -> bool {
        out = std::fopen(current_shard_path().string().c_str(), "wb");
        if (!out) return false;
        std::setvbuf(out, nullptr, _IOFBF, 1 << 20);
        return true;
    };
    auto close_shard = [&]() -> bool {
        if (!out) return true;
        const bool closed = std::fclose(out) == 0;
        out = nullptr;
        if (closed) { shard_paths.push_back(current_shard_path()); return true; }
        std::error_code ec; fs::remove(current_shard_path(), ec);
        return false;
    };
    auto cleanup_shards = [&]() {
        if (out) { std::fclose(out); out = nullptr; }
        for (const auto& path : shard_paths) { std::error_code ec; fs::remove(path, ec); }
        std::error_code ec; fs::remove(current_shard_path(), ec);
    };
    auto rotate_if_needed = [&]() -> bool {
        if (shard_records < 16384) return true;
        if (!close_shard()) return false;
        ++shard_index;
        shard_records = 0;
        return open_shard();
    };
    bool ok = open_shard();
    std::string buffer;
    auto append_u32 = [&](std::uint32_t value) {
        const char* p = reinterpret_cast<const char*>(&value);
        buffer.append(p, sizeof(value));
    };
    auto append_string = [&](std::string_view value) {
        append_u32(static_cast<std::uint32_t>(value.size()));
        buffer.append(value.data(), value.size());
    };
    auto append_list = [&](std::uint32_t list_id) -> bool {
        if (list_id >= cc.header.list_count) return false;
        const auto& list = cc.lists[list_id];
        if (list.offset > cc.header.list_id_count || list.count > cc.header.list_id_count - list.offset)
            return false;
        for (std::uint32_t i = 0; i < list.count; ++i) {
            const std::uint32_t id = cc.list_ids[list.offset + i];
            if (id >= cc.header.string_count) return false;
            append_string(cc.string(id));
        }
        return true;
    };
    // Base records for pages not overridden by the delta overlay.
    for (std::size_t i = 0; i < tracked.size() && ok; ++i) {
        if (latest_entry[i] != std::numeric_limits<std::uint64_t>::max()) continue;
        const std::string& name = tracked[i].name;
        RawRecordHeader hdr{};
        hdr.name_length = static_cast<std::uint32_t>(name.size());
        const auto& rec = cc.records[i];
        if (rec.name_id >= cc.header.string_count || cc.string(rec.name_id) != name) { ok = false; break; }
        if (rec.deps_offset > cc.header.dep_count || rec.deps_count > cc.header.dep_count - rec.deps_offset ||
            rec.reqs_list >= cc.header.list_count || rec.absent_list >= cc.header.list_count) { ok = false; break; }
        hdr.flags = rec.flags;
        hdr.tracked_hash = rec.tracked_hash;
        hdr.hooks_hash = rec.hooks_hash;
        hdr.mtime_seconds = rec.mtime_seconds;
        hdr.mtime_nanoseconds = rec.mtime_nanoseconds;
        hdr.info_size = rec.info_size;
        hdr.dep_count = rec.deps_count;
        hdr.req_count = cc.lists[rec.reqs_list].count;
        hdr.absent_count = cc.lists[rec.absent_list].count;
        buffer.resize(sizeof(hdr));
        std::memcpy(buffer.data(), &hdr, sizeof(hdr));
        buffer.append(name);
        for (std::uint32_t d = 0; d < rec.deps_count; ++d) {
            const std::uint32_t id = cc.dep_ids[rec.deps_offset + d];
            if (id >= cc.header.string_count) { ok = false; break; }
            append_string(cc.string(id));
        }
        if (ok) ok = append_list(rec.reqs_list) && append_list(rec.absent_list);
        if (ok && !rotate_if_needed()) { ok = false; break; }
        if (ok && std::fwrite(buffer.data(), 1, buffer.size(), out) != buffer.size()) ok = false;
        if (ok) ++shard_records;
    }
    // Winning delta records copied verbatim (already checksum/format validated).
    if (ok && std::fseek(delta, static_cast<long>(kPackDeltaHeaderSize), SEEK_SET) != 0) ok = false;
    pos = kPackDeltaHeaderSize;
    parsed = 0;
    while (ok && pos < valid_size) {
        const std::uint64_t entry_start = pos;
        unsigned char entry_header[12]{};
        if (std::fread(entry_header, 1, 12, delta) != 12) { ok = false; break; }
        std::uint32_t length = 0; std::uint64_t checksum = 0;
        std::memcpy(&length, entry_header, 4);
        std::memcpy(&checksum, entry_header + 4, 8);
        if (length > (1u << 24) || length > valid_size - pos - 12) { ok = false; break; }
        payload.resize(length);
        if (length != 0 && std::fread(payload.data(), 1, length, delta) != length) { ok = false; break; }
        if (filesystem::hash_bytes_update(filesystem::kHashBytesSeed, payload.data(), length) != checksum) {
            ok = false; break;
        }
        RawRecordHeader raw_header{};
        const char* name = nullptr; const char* deps = nullptr; const char* reqs = nullptr; const char* absent = nullptr;
        std::size_t raw_pos = 0;
        if (!compact_parse_raw_header(reinterpret_cast<const char*>(payload.data()), length, raw_pos,
                                      raw_header, name, deps, reqs, absent) || raw_pos != length) {
            ok = false; break;
        }
        const auto found = tracked_index.find(std::string_view(name, raw_header.name_length));
        if (found != tracked_index.end() && latest_entry[found->second] == entry_start) {
            if (!rotate_if_needed()) { ok = false; break; }
            if (length != 0 && std::fwrite(payload.data(), 1, length, out) != length) { ok = false; break; }
            ++shard_records;
        }
        pos += 12 + length;
        ++parsed;
    }
    if (ok && (pos != valid_size || parsed != entry_count)) ok = false;
    close_delta();
    if (ok) ok = close_shard();
    else cleanup_shards();
    if (!ok) { cleanup_shards(); reset_info_pack(); return false; }
    {
        std::lock_guard<std::mutex> lock(pack_shards_mutex_);
        for (const auto& shard_path : shard_paths) pack_shard_paths_.push_back(shard_path.string());
    }
    reset_info_pack();
#if defined(__GLIBC__)
    ::malloc_trim(0);
#endif
    return merge_pack_shards(true);
}

void ProjectInfo::ensure_dir_snapshot_loaded() const {
    if (dir_snapshot_loaded_) return;
    dir_snapshot_loaded_ = true;
    dir_snapshot_.clear();
    if (!info_pack_enabled()) return;
    const fs::path path = root / ".nift/public/dir-snapshot.bin";
    auto bytes = filesystem::read_file_checked(path);
    if (!bytes || bytes->size() < 24) return;
    if (std::memcmp(bytes->data(), kDirSnapshotMagic, 16) != 0) return;
    std::uint32_t version = 0, count = 0;
    std::memcpy(&version, bytes->data() + 16, 4);
    std::memcpy(&count, bytes->data() + 20, 4);
    if (version != 1) return;
    std::size_t pos = 24;
    dir_snapshot_.reserve(count);
    for (std::uint32_t i = 0; i < count; ++i) {
        if (pos + 20 > bytes->size()) { dir_snapshot_.clear(); return; }
        std::uint32_t len = 0, nsec = 0, reserved = 0;
        std::int64_t sec = 0;
        std::memcpy(&len, bytes->data() + pos, 4);
        std::memcpy(&sec, bytes->data() + pos + 4, 8);
        std::memcpy(&nsec, bytes->data() + pos + 12, 4);
        std::memcpy(&reserved, bytes->data() + pos + 16, 4);
        pos += 20;
        if (len == 0 || len > (1u << 20) || pos + len > bytes->size()) { dir_snapshot_.clear(); return; }
        dir_snapshot_.emplace(std::string(bytes->data() + pos, len), std::make_pair(sec, nsec));
        pos += len;
    }
}

void ProjectInfo::collect_dir_parents(const TrackedInfo& info, std::unordered_set<std::string>& dirs) const {
#ifndef _WIN32
    std::string out_rel = output_relative_fast(info);
    if (out_rel.empty()) out_rel = relative(output_path(info));
    std::string content_rel = content_relative_fast(info);
    if (content_rel.empty()) content_rel = relative(content_path(info));
#else
    const std::string out_rel = relative(output_path(info));
    const std::string content_rel = relative(content_path(info));
#endif
    if (!out_rel.empty()) dirs.insert(relative_parent_of(out_rel));
    if (!content_rel.empty()) dirs.insert(relative_parent_of(content_rel));
}

void ProjectInfo::record_dir_snapshot_mismatch(const std::string& parent) const {
    dir_snapshot_mismatch_.store(true, std::memory_order_relaxed);
    std::lock_guard<std::mutex> lock(dir_snapshot_mismatch_mutex_);
    if (dir_snapshot_mismatch_parents_.size() < 1u << 20) dir_snapshot_mismatch_parents_.insert(parent);
}

void ProjectInfo::refresh_dir_snapshot(bool refresh_all, const std::vector<std::string>& extra_dirs) {
    if (!info_pack_enabled() || !dir_snapshot_loaded_) return;
    std::error_code ec;
    fs::create_directories(root / ".nift/public", ec);
    if (refresh_all) {
        // Re-stat every known parent plus any newly derived parents.
        std::unordered_map<std::string, std::pair<std::int64_t, std::uint32_t>> updated;
        updated.reserve(dir_snapshot_.size() + 8);
        auto record = [&](const std::string& rel) {
            const auto status = filesystem::dependency_status(root / fs::path(rel));
            if (status.exists && !status.error) updated[rel] = {status.mtime.seconds, status.mtime.nanoseconds};
        };
        for (const auto& entry : dir_snapshot_) record(entry.first);
        for (const auto& rel : extra_dirs) if (!updated.count(rel)) record(rel);
        dir_snapshot_ = std::move(updated);
    } else {
        for (const auto& rel : extra_dirs) {
            const auto status = filesystem::dependency_status(root / fs::path(rel));
            if (status.exists && !status.error) dir_snapshot_[rel] = {status.mtime.seconds, status.mtime.nanoseconds};
            else dir_snapshot_.erase(rel);
        }
    }
    dir_snapshot_mismatch_.store(false, std::memory_order_relaxed);
    { std::lock_guard<std::mutex> lock(dir_snapshot_mismatch_mutex_); dir_snapshot_mismatch_parents_.clear(); }
    const fs::path path = root / ".nift/public/dir-snapshot.bin";
    const fs::path temp = root / ".nift/public/.dir-snapshot.tmp";
    std::string out;
    out.reserve(24 + dir_snapshot_.size() * 64);
    out.append(kDirSnapshotMagic, 16);
    const std::uint32_t version = 1;
    const std::uint32_t count = static_cast<std::uint32_t>(dir_snapshot_.size());
    out.append(reinterpret_cast<const char*>(&version), 4);
    out.append(reinterpret_cast<const char*>(&count), 4);
    for (const auto& entry : dir_snapshot_) {
        const std::uint32_t len = static_cast<std::uint32_t>(entry.first.size());
        const std::int64_t sec = entry.second.first;
        const std::uint32_t nsec = entry.second.second;
        const std::uint32_t reserved = 0;
        out.append(reinterpret_cast<const char*>(&len), 4);
        out.append(reinterpret_cast<const char*>(&sec), 8);
        out.append(reinterpret_cast<const char*>(&nsec), 4);
        out.append(reinterpret_cast<const char*>(&reserved), 4);
        out.append(entry.first);
    }
    std::ofstream file(temp, std::ios::binary | std::ios::trunc);
    if (file) { file.write(out.data(), static_cast<std::streamsize>(out.size())); file.close(); }
    if (file) { std::error_code rename_error; fs::rename(temp, path, rename_error); if (rename_error) fs::remove(temp, rename_error); }
    else fs::remove(temp, ec);
}

bool ProjectInfo::open_for_tracking_mutations() {
    filesystem::clear_thread_dir_fd_cache();
    root = find_project_root();
    if (root.empty()) {
        console::error("not a Nift project");
        return false;
    }
    filesystem::set_build_root(root);
    hybrid_stats_enabled_ = std::getenv("NIFT_HYBRID_STATS") != nullptr;
    if (const char* configured_root = std::getenv("NIFT_FS_ROOT"); configured_root && *configured_root)
        fs_root_boundary_.assign(configured_root);
    else
        fs_root_boundary_.clear();
    lightweight_tracking_ = false;
    if (!load_config()) return false;
    if (!watch_->load(root)) return false;
    if (!project_read::tracking_index_available(root, config)) {
        lightweight_tracking_ = false;
        return open();
    }
    lightweight_tracking_ = true;
    partial_tracked_ = true;
    load_failed_pages();
    return true;
}
bool ProjectInfo::lightweight_lookup(const std::string& name, TrackedInfo& out, bool& found,
                                     std::size_t* total_count) const {
    return project_read::lookup_tracking_entry(root, config, name, out, found, total_count);
}
bool ProjectInfo::lightweight_lookup_batch(const std::vector<std::string>& names,
                                           std::vector<TrackedInfo>& entries,
                                           std::vector<unsigned char>& found,
                                           std::size_t* total_count) const {
    std::size_t count = 0;
    std::string error;
    if (!project_read::load_tracked_targets_batch(root, config, names, entries, found, count, error))
        return false;
    if (total_count) *total_count = count;
    return true;
}
bool ProjectInfo::lightweight_conflict(const TrackedInfo& candidate, bool& conflict, bool& indexed_ok) const {
    return project_read::tracking_conflicts_with_path(root, config, candidate, std::string{}, conflict, indexed_ok);
}
bool ProjectInfo::lightweight_mutate(const std::vector<project_read::TrackingMutation>& mutations,
                                     std::string* error, bool* unsupported) const {
    return project_read::mutate_tracking_registry(root, config, mutations, error, unsupported);
}
bool ProjectInfo::prune_failed_names(const std::vector<std::string>& removed) const {
    if (removed.empty()) return true;
    std::unordered_set<std::string> current, pending;
    if (!read_failed_list(failed_pages_path(), current, &pending)) {
        // Damaged list: leave recovery to the next full build.
        return true;
    }
    bool changed = false;
    for (const auto& name : removed) {
        if (current.erase(name)) changed = true;
        if (pending.erase(name)) changed = true;
    }
    if (!changed) return true;
    const fs::path path = failed_pages_path();
    if (current.empty() && pending.empty()) return filesystem::remove_owned_file(path);
    return filesystem::write_readonly_file(path, page_list_json(current, pending));
}

bool ProjectInfo::open() { return open_impl(nullptr); }

bool ProjectInfo::open_targeted(const std::vector<std::string>& names) { return open_impl(&names); }

bool ProjectInfo::open_authoritative_fast() {
    lightweight_tracking_ = false;
    filesystem::clear_thread_dir_fd_cache();
    root = find_project_root();
    if (root.empty()) return false;
    filesystem::set_build_root(root);
    hybrid_stats_enabled_ = std::getenv("NIFT_HYBRID_STATS") != nullptr;
    if (const char* configured_root = std::getenv("NIFT_FS_ROOT"); configured_root && *configured_root)
        fs_root_boundary_.assign(configured_root);
    else
        fs_root_boundary_.clear();
    partial_tracked_.store(false, std::memory_order_release);
    total_tracked_count_ = 0;
    authoritative_fast_loaded_ = false;
    authoritative_metadata_ = false;
    {
        std::lock_guard<std::mutex> lock(lazy_lookup_mutex_);
        lazy_lookup_cache_.clear();
    }
    // Small/non-authoritative projects are the common hot path for status and
    // no-op builds; avoid even reading config twice when no authoritative
    // marker exists (the full open below reports config errors once).
    if (!filesystem::path_exists(root / ".nift/public/authoritative-metadata")) return false;
    auto fail = [&]() -> bool {
        authoritative_fast_loaded_ = false;
        authoritative_metadata_ = false;
        partial_tracked_.store(false, std::memory_order_release);
        total_tracked_count_ = 0;
        tracked.clear();
        reset_info_pack();
        return false;
    };
    if (!load_config()) return fail();
    if (filesystem::path_exists(root / ".nift/.watch/watched.json")) return fail();
    if (!watch_->load(root) || !watch_->directories.empty()) return fail();
    if (config.strict_values || config.incremental_mode != "modified" ||
        !fs_root_boundary_.empty() || fast_content_dir_.empty() || fast_output_dir_.empty())
        return fail();
    const fs::path marker = root / ".nift/public/authoritative-metadata";
    if (!filesystem::path_exists(marker)) return fail();
    auto marker_bytes = filesystem::read_file_checked(marker);
    if (!marker_bytes || *marker_bytes != "NIFT authoritative metadata v1\n") return fail();
    if (filesystem::path_exists(root / ".nift/.unfinished")) return fail();
    if (filesystem::path_exists(pack_delta_path(root))) {
        // A delta is validated below, but only reasonably small append sets
        // qualify; larger ones fall back to the full tracked loader.
        std::error_code dec;
        const auto delta_size = fs::file_size(pack_delta_path(root), dec);
        if (dec || delta_size > (64ull << 20)) return fail();
    }
    std::size_t packed_count = 0;
    bool packed_authoritative = false;
    if (!packed_metadata_header_for_targets(packed_count, packed_authoritative) ||
        !packed_authoritative || packed_count < info_pack_threshold()) return fail();
    total_tracked_count_ = packed_count;
    partial_tracked_.store(true, std::memory_order_release);
    authoritative_metadata_ = true;
    authoritative_fast_loaded_ = true;
    ensure_info_pack_loaded();
    if (!compact_cache_ || !compact_cache_->authoritative ||
        compact_cache_->header.append_size != 0 ||
        compact_cache_->header.tracked_count != total_tracked_count_ ||
        !compact_delta_clean_)
        return fail();
    if (compact_cache_->append_entries.size() > 100000) return fail();
    ensure_dir_snapshot_loaded();
    if (!dir_snapshot_loaded_ || dir_snapshot_.empty()) return fail();
    {
        std::unordered_set<std::string> failed, pending;
        if (!read_failed_list(failed_pages_path(), failed, &pending) || !failed.empty() || !pending.empty()) return fail();
        failed_pages_.clear();
        pending_pages_.clear();
        failed_pages_dirty_ = false;
    }
    AuthFastSidecar side{};
    if (!read_auth_fast_sidecar(root, side)) return fail();
    const auto& header = compact_cache_->header;
    if (side.page_header_hash != header.header_hash || side.page_payload_hash != header.payload_hash ||
        side.tracked_count != header.tracked_count ||
        side.config_fingerprint != auth_config_fingerprint(config, target_)) return fail();
    project_read::TrackedCacheSource source;
    if (!project_read::validate_tracked_cache_source(root, config, source)) return fail();
    if (side.source_hash != source.source_hash || side.config_hash != source.config_hash ||
        side.source_size != source.source_size || side.source_digest != source.source_digest ||
        side.tracked_count != source.tracked_count ||
        side.mtime_seconds != static_cast<std::uint64_t>(source.mtime_seconds) ||
        side.ctime_seconds != static_cast<std::uint64_t>(source.ctime_seconds) ||
        side.times != (static_cast<std::uint64_t>(source.mtime_nanoseconds) |
                       (static_cast<std::uint64_t>(source.ctime_nanoseconds) << 32))) return fail();
    std::uint64_t delta_hash = 0;
    std::uint64_t delta_size = 0;
    if (filesystem::path_exists(pack_delta_path(root))) {
        auto bytes = filesystem::read_file_checked(pack_delta_path(root));
        if (!bytes || bytes->size() > (64ull << 20)) return fail();
        delta_size = bytes->size();
        delta_hash = filesystem::hash_bytes(*bytes);
    }
    if (side.delta_hash != delta_hash || side.delta_size != delta_size) return fail();
    if (const char* stats = std::getenv("NIFT_AUTH_FAST_STATS"); stats && *stats && std::string(stats) != "0")
        std::fprintf(stderr, "NIFT_AUTH_FAST_STATS path=fast pages=%zu delta_entries=%zu\n",
                     total_tracked_count_, compact_cache_->append_entries.size());
    return true;
}

bool ProjectInfo::open_impl(const std::vector<std::string>* target_names) {
    lightweight_tracking_ = false;
    filesystem::clear_thread_dir_fd_cache();
    root = find_project_root();
    if (root.empty()) {
        console::error("not a Nift project");
        return false;
    }
    filesystem::set_build_root(root);
    hybrid_stats_enabled_ = std::getenv("NIFT_HYBRID_STATS") != nullptr;
    if (const char* configured_root = std::getenv("NIFT_FS_ROOT"); configured_root && *configured_root)
        fs_root_boundary_.assign(configured_root);
    else
        fs_root_boundary_.clear();
    std::error_code public_ec;
    const bool had_public = fs::is_directory(root / ".nift/public", public_ec);
    partial_tracked_.store(false, std::memory_order_release);
    total_tracked_count_ = 0;
    {
        std::lock_guard<std::mutex> lock(lazy_lookup_mutex_);
        lazy_lookup_cache_.clear();
    }
    if (target_names && !target_names->empty()) {
        if (!load_config()) return false;
        if (!watch_->load(root)) return false;
        if (!config.strict_values && watch_->directories.empty()) {
            const bool modified_mode = config.incremental_mode == "modified";
            bool metadata_prechecked = false;
            bool packed_ok = false;
            bool packed_authoritative = false;
            std::size_t packed_count = 0;
            if (modified_mode) {
                packed_ok = packed_metadata_header_for_targets(packed_count, packed_authoritative);
                metadata_prechecked = true;
            }
            if (!metadata_prechecked || (packed_ok && packed_authoritative)) {
                std::vector<TrackedInfo> entries;
                std::size_t count = 0;
                std::string error;
                const bool loaded_targets = project_read::load_tracked_targets(root, config, *target_names, entries, count, error);
                const bool threshold_ok = count >= info_pack_threshold();
                bool metadata_ok = true;
                if (modified_mode) {
                    metadata_ok = packed_ok && packed_authoritative &&
                        (packed_count == count ||
                         project_read::tracking_overlay_metadata_matches(root, config, packed_count));
                }
                const bool hooks_ok = loaded_targets && project_read::discover_target_hooks(root, config, entries, error);
                if (loaded_targets && threshold_ok && metadata_ok && hooks_ok) {
                    tracked = std::move(entries);
                    invalidate_tracked_indexes();
                    has_build_dependencies = false;
                    for (const auto& info : tracked)
                        has_build_dependencies = has_build_dependencies || !info.pipeline().depends.empty();
                    load_failed_pages();
                    if (!failed_pages_dirty_) {
                        partial_tracked_ = true;
                        total_tracked_count_ = count;
                        authoritative_metadata_ = modified_mode;
                        fresh_metadata_ = false;
                        converted_authoritative_ = false;
                        reload_identity_catalogue();
                        ensure_dir_snapshot_loaded();
                        return true;
                    }
                    tracked.clear();
                    failed_pages_.clear();
                    failed_pages_dirty_ = false;
                }
            }
        }
    }
    bool ok=load_config() && load_tracking() && watch_->load(root);
    if(ok){
        mem_stat("open:tracked+watch");
        reload_identity_catalogue();load_failed_pages();ensure_info_pack_loaded();ensure_dir_snapshot_loaded();
        mem_stat("open:page-cache+dir-snapshot");
        if (info_pack_enabled() && !config.strict_values) {
            const fs::path marker = root / ".nift/public/authoritative-metadata";
            if (filesystem::path_exists(marker)) {
                authoritative_metadata_ = true;
                if (auto contents = filesystem::read_file_checked(marker);
                    contents && contents->find("pending-cleanup") != std::string::npos)
                    converted_authoritative_ = true;
            } else if (compact_cache_ && compact_cache_->authoritative) {
                // A crash after atomically publishing the database but before
                // writing the marker leaves an authoritative cache. Treat it
                // as authoritative; the next build writes the marker.
                authoritative_metadata_ = true;
            } else if (!had_public) {
                // A brand-new project (or one whose derived metadata directory
                // was removed) becomes authoritative only on a full build,
                // never on a targeted build that cannot publish the database.
                fresh_metadata_ = true;
            }
        }
    }
    return ok;
}

bool ProjectInfo::ensure_full_tracked_loaded() const {
    if (!partial_tracked_.load(std::memory_order_acquire)) return true;
    std::lock_guard<std::recursive_mutex> lock(materialize_mutex_);
    if (!partial_tracked_.load(std::memory_order_acquire)) return true;
    auto* self = const_cast<ProjectInfo*>(this);
    self->retired_tracked_storage_.push_back(std::make_unique<std::vector<TrackedInfo>>(std::move(self->tracked)));
    self->tracked = std::vector<TrackedInfo>{};
    if (self->authoritative_fast_loaded_) {
        self->authoritative_fast_loaded_ = false;
        self->reset_info_pack();
    }
    if (!self->load_tracking()) return false;
    self->partial_tracked_ = false;
    self->total_tracked_count_ = self->tracked.size();
    self->reload_identity_catalogue();
    self->load_failed_pages();
    self->ensure_info_pack_loaded();
    self->ensure_dir_snapshot_loaded();
    return true;
}

bool ProjectInfo::activate_authoritative_metadata(bool cleanup_required) {
    if (!info_pack_enabled() || config.strict_values) return false;
    std::error_code ec;
    fs::create_directories(root / ".nift/public", ec);
    if (ec) return false;
    const fs::path marker = root / ".nift/public/authoritative-metadata";
    if (!filesystem::path_exists(marker)) {
        const std::string state = cleanup_required ? "pending-cleanup" : "pending";
        if (!filesystem::write_file(marker, "NIFT authoritative metadata " + state + "\n")) return false;
        if (cleanup_required) converted_authoritative_ = true;
    }
    authoritative_metadata_ = true;
    return true;
}

void ProjectInfo::retire_authoritative_metadata_if_disabled() {
    if (info_pack_enabled() && !config.strict_values) return;
    std::error_code ec;
    bool retired = false;
    const fs::path marker = root / ".nift/public/authoritative-metadata";
    if (filesystem::path_exists(marker)) { filesystem::remove_owned_file(marker); retired = true; }
    const fs::path db = root / ".nift/public/page-cache.bin";
    if (filesystem::path_exists(db)) { filesystem::remove_owned_file(db); retired = true; }
    const fs::path delta = pack_delta_path(root);
    if (filesystem::path_exists(delta)) { filesystem::remove_owned_file(delta); retired = true; }
    if (retired) {
        std::error_code side_ec;
        fs::remove(auth_fast_path(root), side_ec);
    }
    authoritative_metadata_ = false;
    fresh_metadata_ = false;
    converted_authoritative_ = false;
    reset_info_pack();
}

bool ProjectInfo::finalize_authoritative_metadata() {
    if (!authoritative_metadata_) return true;
    const fs::path marker = root / ".nift/public/authoritative-metadata";
    if (!filesystem::write_file(marker, "NIFT authoritative metadata v1\n")) return false;
    converted_authoritative_ = false;
    test_cancel_pause("before-sidecar");
    if (!build_cancel::requested()) (void)write_authoritative_fast_sidecar();
    return true;
}

bool ProjectInfo::write_authoritative_fast_sidecar() const {
    const fs::path path = auth_fast_path(root);
    auto discard = [&]() -> bool {
        std::error_code ec;
        fs::remove(path, ec);
        return true;
    };
    if (!authoritative_metadata_) return discard();
    std::size_t packed_count = 0;
    bool packed_authoritative = false;
    std::uint64_t page_header_hash = 0, page_payload_hash = 0, base_append_size = 0;
    if (compact_cache_) {
        if (!compact_cache_->authoritative || compact_cache_->header.append_size != 0 || !compact_delta_clean_)
            return discard();
        packed_count = static_cast<std::size_t>(compact_cache_->header.tracked_count);
        packed_authoritative = true;
        page_header_hash = compact_cache_->header.header_hash;
        page_payload_hash = compact_cache_->header.payload_hash;
    } else if (!packed_metadata_header_identity(packed_count, packed_authoritative,
                                                page_header_hash, page_payload_hash, base_append_size) ||
               !packed_authoritative || base_append_size != 0) {
        return discard();
    }
    project_read::TrackedCacheSource source;
    if (!project_read::validate_tracked_cache_source(root, config, source)) return discard();
    if (source.tracked_count != packed_count) return discard();
    AuthFastSidecar side{};
    std::memcpy(side.magic, kAuthFastMagic, sizeof(side.magic));
    side.version = 1;
    side.page_header_hash = page_header_hash;
    side.page_payload_hash = page_payload_hash;
    side.source_hash = source.source_hash;
    side.config_hash = source.config_hash;
    side.source_size = source.source_size;
    side.source_digest = source.source_digest;
    side.tracked_count = source.tracked_count;
    side.config_fingerprint = auth_config_fingerprint(config, target_);
    side.mtime_seconds = static_cast<std::uint64_t>(source.mtime_seconds);
    side.ctime_seconds = static_cast<std::uint64_t>(source.ctime_seconds);
    side.times = static_cast<std::uint64_t>(source.mtime_nanoseconds) |
                 (static_cast<std::uint64_t>(source.ctime_nanoseconds) << 32);
    if (filesystem::path_exists(pack_delta_path(root))) {
        auto bytes = filesystem::read_file_checked(pack_delta_path(root));
        if (!bytes || bytes->size() > (64ull << 20)) return discard();
        side.delta_size = bytes->size();
        side.delta_hash = filesystem::hash_bytes(*bytes);
    }
    side.checksum = auth_fast_checksum(side);
    std::string bytes(reinterpret_cast<const char*>(&side), sizeof(side));
    const fs::path temp = path.string() + ".tmp";
    if (!filesystem::write_file(temp, bytes)) return discard();
    std::error_code ec;
    fs::rename(temp, path, ec);
    if (ec) { fs::remove(temp, ec); return discard(); }
    return true;
}

bool ProjectInfo::load_config() {
    invalidate_content_model();
    const fs::path path = root / ".nift/config.json";
    std::string error;
    if (!project_read::load_config(root, config, error)) {
        console::error(console::path(relative(path), true) + ": " + error);
        return false;
    }
#ifndef _WIN32
    fast_content_dir_ = simple_relative_directory(config.content_dir);
    fast_output_dir_ = simple_relative_directory(config.output_dir);
#endif
    return true;
}

bool ProjectInfo::load_tracking() {
    invalidate_hierarchy();
    const fs::path path = root / ".nift/tracked.json";
    std::string error;
    std::string pending_sidecar_cache;
    if (!project_read::load_tracking(root, config, tracked, error, &pending_sidecar_cache)) {
        console::error(console::path(relative(path), true) + ": " + error);
        tracked.clear();
        return false;
    }
    if (!pending_sidecar_cache.empty()) {
        std::lock_guard<std::mutex> lock(pending_sidecar_cache_mutex_);
        pending_sidecar_cache_ = std::move(pending_sidecar_cache);
    }
    invalidate_tracked_indexes();
    partial_tracked_ = false;
    total_tracked_count_ = tracked.size();
    has_build_dependencies=false;
    for(const auto& info:tracked) has_build_dependencies=has_build_dependencies||!info.pipeline().depends.empty();
    return true;
}


void ProjectInfo::flush_pending_sidecar_cache() {
#ifndef _WIN32
    std::string pending;
    {
        std::lock_guard<std::mutex> lock(pending_sidecar_cache_mutex_);
        pending.swap(pending_sidecar_cache_);
    }
    if (!pending.empty()) filesystem::write_file(root / ".nift/public/sidecar-cache.bin", pending);
#endif
}

void ProjectInfo::note_tracked_added(const TrackedInfo& info) {
    project_read::TrackingMutation m;
    m.kind = project_read::TrackingMutation::Kind::Add;
    m.info = info;
    pending_tracking_mutations_.push_back(std::move(m));
}
void ProjectInfo::note_tracked_removed(const TrackedInfo& info) {
    project_read::TrackingMutation m;
    m.kind = project_read::TrackingMutation::Kind::Remove;
    m.info = info;
    pending_tracking_mutations_.push_back(std::move(m));
}
void ProjectInfo::clear_pending_tracking_mutations() const { pending_tracking_mutations_.clear(); }

bool ProjectInfo::save_tracking() const {
    if (partial_tracked_ && !ensure_full_tracked_loaded()) return false;
    if (!pending_tracking_mutations_.empty()) {
        bool unsupported = false;
        std::string mutation_error;
        const bool overlay_ok = project_read::mutate_tracking_registry(
            root, config, pending_tracking_mutations_, &mutation_error, &unsupported);
        if (overlay_ok) {
            pending_tracking_mutations_.clear();
            return true;
        }
        if (!unsupported) {
            if (!mutation_error.empty()) console::error(mutation_error);
            return false;
        }
        pending_tracking_mutations_.clear();
    }
    for (const auto& info : tracked) {
        if (project_read::tracking_template_conflicts(root, config, info)) {
            console::error("tracked template path cannot be the same as its content or output path");
            return false;
        }
    }
    rebuild_tracked_index();
    invalidate_hierarchy();
    // Stream the compact registry directly instead of building a second full
    // JSON DOM for every entry. On large migrations this avoids a multi-GB
    // transient allocation and writes a smaller tracked.json; the loader and
    // cache accept either compact or pretty JSON.
    std::size_t estimated = 32;
    for (const auto& info : tracked) {
        std::size_t fields = 64 + info.name.size() + info.title.size() + info.template_path.size() +
                             info.content_ext_value().size() + info.output_ext_value().size();
        if (info.type_value()) fields += 16 + info.type_value()->size();
        if (info.frontmatter_value()) fields += 24 + info.frontmatter_value()->size();
        if (info.paginate_value()) {
            fields += 64;
            if (info.paginate_value()->template_path) fields += 18 + info.paginate_value()->template_path->size();
            if (info.paginate_value()->separator_path) fields += 18 + info.paginate_value()->separator_path->size();
        }
        for (const auto& hook : info.build_hooks_value()) fields += 8 + hook.first.size() + hook.second.size();
        for (const auto& name : info.pipeline().depends) fields += 4 + name.size();
        estimated += fields;
    }
    std::string out;
    out.reserve(estimated);
    auto append_string = [&](const std::string& value) {
        json::Document::append_escaped_string(out, value);
    };
    out += "{\"tracked\":[";
    bool first_entry = true;
    for (const auto& info : tracked) {
        if (!first_entry) out.push_back(',');
        first_entry = false;
        out += "{\"name\":\"";
        append_string(info.name);
        out += "\",\"title\":\"";
        append_string(info.title);
        out.push_back('"');
        if (!info.template_path.empty()) {
            out += ",\"template\":\"";
            append_string(info.template_path);
            out.push_back('"');
        }
        if (!info.content_ext_value().empty()) {
            out += ",\"content-ext\":\"";
            append_string(info.content_ext_value());
            out.push_back('"');
        }
        if (!info.output_ext_value().empty()) {
            out += ",\"output-ext\":\"";
            append_string(info.output_ext_value());
            out.push_back('"');
        }
        if (info.minify_value().has_value()) {
            out += ",\"minify\":";
            out += *info.minify_value() ? "true" : "false";
        }
        if (info.paginate_value().has_value()) {
            out += ",\"paginate\":{\"items-per-page\":";
            out += std::to_string(info.paginate_value()->items_per_page);
            if (info.paginate_value()->template_path.has_value()) {
                out += ",\"template\":\"";
                append_string(*info.paginate_value()->template_path);
                out.push_back('"');
            }
            if (info.paginate_value()->separator_path.has_value()) {
                out += ",\"separator\":\"";
                append_string(*info.paginate_value()->separator_path);
                out.push_back('"');
            }
            out.push_back('}');
        }
        if (info.type_value()) {
            out += ",\"type\":\"";
            append_string(*info.type_value());
            out.push_back('"');
        }
        if (info.frontmatter_value()) {
            out += ",\"frontmatter\":\"";
            append_string(*info.frontmatter_value());
            out.push_back('"');
        }
        for (const auto& hook : info.build_hooks_value()) {
            out += ",\"";
            append_string(hook.first);
            out += "\":\"";
            append_string(hook.second);
            out.push_back('"');
        }
        if (!info.pipeline().depends.empty()) {
            out += ",\"depends\":[";
            bool first = true;
            for (const auto& name : info.pipeline().depends) {
                if (!first) out.push_back(',');
                first = false;
                out.push_back('"');
                append_string(name);
                out.push_back('"');
            }
            out.push_back(']');
        }
        out.push_back('}');
    }
    out += "]}\n";
    return project_read::write_tracking_document(root, out);
}

void ProjectInfo::invalidate_tracked_indexes() const {
    std::lock_guard<std::mutex> lock(tracked_index_mutex_);
    tracked_index_.clear();
    {
        std::lock_guard<std::mutex> output_lock(tracked_output_index_mutex_);
        tracked_output_index_.clear();
        tracked_output_index_valid_ = false;
        output_owner_index_.clear();
        paginated_owner_index_.clear();
        output_owner_index_valid_ = false;
    }
    tracked_index_size_.store(static_cast<std::size_t>(-1), std::memory_order_release);
}

void ProjectInfo::rebuild_tracked_index_locked() const {
    tracked_index_.clear();
    tracked_index_.reserve(tracked.size());
    for (std::size_t i = 0; i < tracked.size(); ++i) tracked_index_[tracked[i].name] = i;
    {
        std::lock_guard<std::mutex> lock(tracked_output_index_mutex_);
        tracked_output_index_.clear();
        tracked_output_index_valid_ = false;
        output_owner_index_.clear();
        paginated_owner_index_.clear();
        output_owner_index_valid_ = false;
    }
    tracked_index_size_.store(tracked.size(), std::memory_order_release);
}

void ProjectInfo::rebuild_tracked_index() const {
    std::lock_guard<std::mutex> lock(tracked_index_mutex_);
    rebuild_tracked_index_locked();
}

void ProjectInfo::ensure_tracked_index() const {
    if (tracked_index_size_.load(std::memory_order_acquire) == tracked.size()) return;
    std::lock_guard<std::mutex> lock(tracked_index_mutex_);
    if (tracked_index_size_.load(std::memory_order_relaxed) == tracked.size()) return;
    rebuild_tracked_index_locked();
}

std::optional<std::string> ProjectInfo::output_owner(const fs::path& canonical_path) const {
    if (partial_tracked_) ensure_full_tracked_loaded();
    ensure_tracked_index();
    std::lock_guard<std::mutex> lock(tracked_output_index_mutex_);
    if (!output_owner_index_valid_) {
        output_owner_index_.clear();
        paginated_owner_index_.clear();
        for (const auto& info : tracked) {
            std::error_code error;
            const fs::path output = fs::weakly_canonical(output_path(info), error);
            output_owner_index_.emplace((error ? output_path(info).lexically_normal() : output).generic_string(), info.name);
            if (info.paginate_value()) {
                // Pages 2..N: <dir>/<stem>-N<ext>, or <dir>/N<ext> for "/" and "x/" names.
                const fs::path page2 = pagination_output_path(info, 2);
                const std::string extension = info.output_ext_value().empty() ? config.output_ext : info.output_ext_value();
                const std::string file = page2.filename().generic_string();
                const std::string prefix = file.substr(0, file.size() - extension.size() - 1);
                const fs::path directory = fs::weakly_canonical(page2.parent_path(), error);
                paginated_owner_index_.push_back({(error ? page2.parent_path().lexically_normal() : directory).generic_string(), prefix, extension, info.name});
            }
        }
        output_owner_index_valid_ = true;
    }
    const auto it = output_owner_index_.find(canonical_path.generic_string());
    if (it != output_owner_index_.end()) return it->second;
    const std::string directory = canonical_path.parent_path().generic_string();
    const std::string file = canonical_path.filename().generic_string();
    for (const auto& owner : paginated_owner_index_) {
        if (owner.directory != directory || file.size() <= owner.prefix.size() + owner.extension.size()) continue;
        if (file.compare(0, owner.prefix.size(), owner.prefix) != 0) continue;
        if (file.compare(file.size() - owner.extension.size(), owner.extension.size(), owner.extension) != 0) continue;
        const std::string number = file.substr(owner.prefix.size(), file.size() - owner.prefix.size() - owner.extension.size());
        if (!number.empty() && number.find_first_not_of("0123456789") == std::string::npos && number != "0" && number != "1" && number[0] != '0')
            return owner.name;
    }
    return std::nullopt;
}

bool ProjectInfo::is_tracked_output(const fs::path& path) const {
    if (partial_tracked_) ensure_full_tracked_loaded();
    ensure_tracked_index();
    std::lock_guard<std::mutex> lock(tracked_output_index_mutex_);
    if (!tracked_output_index_valid_) {
        tracked_output_index_.clear();
        tracked_output_index_.reserve(tracked.size());
        for (const auto& info : tracked)
            tracked_output_index_.insert(output_path(info).lexically_normal().generic_string());
        tracked_output_index_valid_ = true;
    }
    return tracked_output_index_.count(path.lexically_normal().generic_string()) != 0;
}

TrackedInfo* ProjectInfo::find(const std::string& name) {
    if (partial_tracked_.load(std::memory_order_acquire)) {
        std::lock_guard<std::recursive_mutex> lock(materialize_mutex_);
        if (partial_tracked_.load(std::memory_order_acquire)) {
            ensure_tracked_index();
            auto partial_it = tracked_index_.find(name);
            if (partial_it != tracked_index_.end()) return &tracked[partial_it->second];
            const TrackedInfo* peek = lookup_tracked_no_materialize(name);
            if (!peek) return nullptr;
            if (!partial_tracked_.load(std::memory_order_acquire)) return const_cast<TrackedInfo*>(peek);
            if (!ensure_full_tracked_loaded()) return nullptr;
        }
    }
    ensure_tracked_index();
    const auto it = tracked_index_.find(name);
    return it == tracked_index_.end() ? nullptr : &tracked[it->second];
}

const TrackedInfo* ProjectInfo::find(const std::string& name) const {
    if (partial_tracked_.load(std::memory_order_acquire)) {
        std::lock_guard<std::recursive_mutex> lock(materialize_mutex_);
        if (partial_tracked_.load(std::memory_order_acquire)) {
            ensure_tracked_index();
            auto partial_it = tracked_index_.find(name);
            if (partial_it != tracked_index_.end()) return &tracked[partial_it->second];
            const TrackedInfo* peek = lookup_tracked_no_materialize(name);
            if (!peek) return nullptr;
            if (!partial_tracked_.load(std::memory_order_acquire)) return peek;
            if (!ensure_full_tracked_loaded()) return nullptr;
        }
    }
    ensure_tracked_index();
    const auto it = tracked_index_.find(name);
    return it == tracked_index_.end() ? nullptr : &tracked[it->second];
}

const TrackedInfo* ProjectInfo::lookup_tracked_no_materialize(const std::string& name) const {
    if (!partial_tracked_.load(std::memory_order_acquire)) return find(name);
    std::lock_guard<std::recursive_mutex> lock(materialize_mutex_);
    if (!partial_tracked_.load(std::memory_order_acquire)) return find(name);
    ensure_tracked_index();
    {
        const auto it = tracked_index_.find(name);
        if (it != tracked_index_.end()) return &tracked[it->second];
    }
    {
        std::lock_guard<std::mutex> lock(lazy_lookup_mutex_);
        const auto cached = lazy_lookup_cache_.find(name);
        if (cached != lazy_lookup_cache_.end())
            return cached->second ? &*cached->second : nullptr;
    }
    std::vector<TrackedInfo> entries;
    std::size_t count = 0;
    std::string error;
    const bool indexed = project_read::load_tracked_targets(root, config, {name}, entries, count, error);
    if (indexed) {
        std::optional<TrackedInfo> value;
        if (!entries.empty()) value = std::move(entries.front());
        std::lock_guard<std::mutex> lock(lazy_lookup_mutex_);
        auto [inserted, ok] = lazy_lookup_cache_.emplace(name, std::move(value));
        (void)ok;
        return inserted->second ? &*inserted->second : nullptr;
    }
    // The index could not be trusted (for example it was removed or its source
    // changed since open): fall back to the complete project model.
    if (ensure_full_tracked_loaded()) return find(name);
    return nullptr;
}

std::shared_ptr<const content_model::Model> ProjectInfo::content_model_value() const {
    std::lock_guard<std::mutex> lock(content_model_mutex_);
    if (!content_model_value_) {
        content_model_value_ = std::make_shared<const content_model::Model>(
            content_model::load(root, config.schema_files, config.taxonomy_files));
    }
    return content_model_value_;
}

std::shared_ptr<const HierarchyIndex> ProjectInfo::hierarchy_index() const {
    if (partial_tracked_) ensure_full_tracked_loaded();
    std::lock_guard<std::mutex> lock(hierarchy_mutex_);
    if (!hierarchy_) {
        hierarchy_ = std::make_shared<const HierarchyIndex>(HierarchyIndex::build(tracked));
        // Publish the compact structural fingerprint once when the index is
        // built. The immutable fingerprint is cached in the index; per-page
        // incremental checks must not rehash the whole hierarchy or re-read
        // the fingerprint file for every consumer.
        const fs::path path = root / ".nift/hierarchy.fingerprint";
        const std::string& fingerprint = hierarchy_->fingerprint();
        if (auto existing = filesystem::read_file_checked(path); !existing || *existing != fingerprint)
            filesystem::write_file(path, fingerprint);
    }
    return hierarchy_;
}

std::string ProjectInfo::refresh_hierarchy_fingerprint() const {
    const auto hi = hierarchy_index();
    if (!hi) return {};
    return hi->fingerprint();
}

std::shared_ptr<const nift::RuntimeValue> ProjectInfo::runtime_project_value() const {
    if (partial_tracked_) ensure_full_tracked_loaded();
    std::lock_guard<std::mutex> lock(project_value_mutex_);
    if (!runtime_project_value_) {
        const auto content_model = content_model_value();
        const auto project_value = make_project_value(root, config, tracked, content_model.get());
        if (project_fingerprint_.empty()) {
            project_fingerprint_ = project_fingerprint_of(*project_value);
            write_project_fingerprint(project_fingerprint_);
        }
        runtime_project_value_ = std::make_shared<const nift::RuntimeValue>(
            nift::runtime_from_json(*project_value));
    }
    return runtime_project_value_;
}

std::string ProjectInfo::project_fingerprint_of(const json::Document& model) {
    const std::string serialized = model.dump(0);
    std::uint64_t hash = 1469598103934665603ull;
    for (unsigned char byte : serialized) {
        hash ^= byte;
        hash *= 1099511628211ull;
    }
    char buffer[32];
    std::snprintf(buffer, sizeof(buffer), "%016llx", static_cast<unsigned long long>(hash));
    return std::string(buffer);
}

void ProjectInfo::refresh_project_fingerprint() const {
    if (partial_tracked_) ensure_full_tracked_loaded();
    std::lock_guard<std::mutex> lock(project_value_mutex_);
    if (project_fingerprint_.empty()) {
        const auto content_model = content_model_value();
        const auto model = make_project_value(root, config, tracked, content_model.get());
        project_fingerprint_ = project_fingerprint_of(*model);
        write_project_fingerprint(project_fingerprint_);
    }
}

void ProjectInfo::invalidate_project_value() const {
    std::lock_guard<std::mutex> lock(project_value_mutex_);
    runtime_project_value_.reset();
    project_fingerprint_.clear();
}

void ProjectInfo::invalidate_content_model() const {
    {
        std::lock_guard<std::mutex> lock(content_model_mutex_);
        content_model_value_.reset();
    }
    invalidate_project_value();
}

void ProjectInfo::invalidate_hierarchy() const {
    {
        std::lock_guard<std::mutex> lock(hierarchy_mutex_);
        hierarchy_.reset();
    }
    invalidate_project_value();
}

void ProjectInfo::write_project_fingerprint(const std::string& fingerprint) const {
    const fs::path path = root / ".nift/project.fingerprint";
    if (auto existing = filesystem::read_file_checked(path); existing && *existing == fingerprint)
        return;
    filesystem::write_file(path, fingerprint);
}

bool ProjectInfo::conflicts_with_tracked_path(const TrackedInfo& candidate, const std::string& ignored_name) const {
    if (partial_tracked_) ensure_full_tracked_loaded();
    const fs::path candidate_content = content_path(candidate).lexically_normal();
    const fs::path candidate_output = output_path(candidate).lexically_normal();
    for (const auto& existing : tracked) {
        if (!ignored_name.empty() && existing.name == ignored_name) continue;
        if (content_path(existing).lexically_normal() == candidate_content ||
            output_path(existing).lexically_normal() == candidate_output)
            return true;
    }
    return false;
}

void ProjectInfo::invalidate_tracked_index() {
    tracked_index_size_ = static_cast<std::size_t>(-1);
    invalidate_hierarchy();
}


#ifndef _WIN32
namespace {
std::string simple_relative_directory(const std::string& directory) {
    if (directory.empty() || directory.front() == '/' || directory.find('\\') != std::string::npos)
        return {};
    std::string result;
    result.reserve(directory.size() + 1);
    std::size_t start = 0;
    while (start < directory.size()) {
        const std::size_t slash = directory.find('/', start);
        const std::size_t end = slash == std::string::npos ? directory.size() : slash;
        const std::string_view segment(directory.data() + start, end - start);
        if (segment.empty() || segment == "." || segment == "..") return {};
        result += segment;
        result.push_back('/');
        if (slash == std::string::npos) break;
        start = slash + 1;
    }
    return result;
}

bool simple_relative_path_view(std::string_view path, bool allow_trailing_slash = false) {
    if (path.empty() || path.front() == '/') return false;
    const char* const data = path.data();
    const std::size_t size = path.size();
#if defined(__SSE2__)
    const __m128i slash = _mm_set1_epi8('/');
    const __m128i backslash = _mm_set1_epi8('\\');
    std::size_t segment_start = 0;
    auto process_slashes = [&](unsigned mask, std::size_t base) -> bool {
        while (mask) {
            const unsigned bit = static_cast<unsigned>(__builtin_ctz(mask));
            mask &= mask - 1;
            const std::size_t at = base + bit;
            const std::size_t length = at - segment_start;
            if (length == 0) return false;
            if (length == 1 && data[segment_start] == '.') return false;
            if (length == 2 && data[segment_start] == '.' && data[segment_start + 1] == '.') return false;
            if (at + 1 == size) { if (!allow_trailing_slash) return false; segment_start = size; return true; }
            segment_start = at + 1;
        }
        return true;
    };
    std::size_t pos = 0;
    for (; pos + 16 <= size; pos += 16) {
        const __m128i bytes = _mm_loadu_si128(reinterpret_cast<const __m128i*>(data + pos));
        const unsigned back = static_cast<unsigned>(_mm_movemask_epi8(_mm_cmpeq_epi8(bytes, backslash)));
        if (back) return false;
        const unsigned slashes = static_cast<unsigned>(_mm_movemask_epi8(_mm_cmpeq_epi8(bytes, slash)));
        if (slashes && !process_slashes(slashes, pos)) return false;
    }
    if (pos < size) {
        alignas(16) unsigned char tail[16]{};
        std::memcpy(tail, data + pos, size - pos);
        const __m128i bytes = _mm_loadu_si128(reinterpret_cast<const __m128i*>(tail));
        const unsigned back = static_cast<unsigned>(_mm_movemask_epi8(_mm_cmpeq_epi8(bytes, backslash)));
        if (back) return false;
        unsigned slashes = static_cast<unsigned>(_mm_movemask_epi8(_mm_cmpeq_epi8(bytes, slash)));
        slashes &= (1u << (size - pos)) - 1u;
        if (slashes && !process_slashes(slashes, pos)) return false;
    }
    if (segment_start == size) return allow_trailing_slash;
    const std::size_t length = size - segment_start;
    if (length == 0) return false;
    if (length == 1 && data[segment_start] == '.') return false;
    if (length == 2 && data[segment_start] == '.' && data[segment_start + 1] == '.') return false;
    return true;
#else
    const char* const end = data + size;
    if (std::memchr(data, '\\', size) != nullptr) return false;
    const char* p = data;
    while (p < end) {
        const char* slash = static_cast<const char*>(
            std::memchr(p, '/', static_cast<std::size_t>(end - p)));
        const char* segment_end = slash ? slash : end;
        const std::size_t length = static_cast<std::size_t>(segment_end - p);
        if (length == 0) return false;
        if (length == 1 && p[0] == '.') return false;
        if (length == 2 && p[0] == '.' && p[1] == '.') return false;
        if (!slash) return true;
        if (allow_trailing_slash && slash + 1 == end) return true;
        p = slash + 1;
    }
    return false;
#endif
}

std::string join_root_native(const fs::path& root, const std::string& relative) {
    std::string result = root.native();
    if (result.empty() || result.back() != '/') result.push_back('/');
    result += relative;
    return result;
}
}

std::string ProjectInfo::content_relative_fast(const TrackedInfo& info) const {
    std::string result;
    if (!content_relative_fast_into(info, result)) result.clear();
    return result;
}

bool ProjectInfo::content_relative_fast_into(const TrackedInfo& info, std::string& result) const {
    const std::string& directory = fast_content_dir_;
    if (directory.empty()) return false;
    const std::string& extension = info.content_ext_value().empty() ? config.content_ext : info.content_ext_value();
    result.clear();
    if (info.name == "/") {
        result.reserve(directory.size() + 5 + extension.size());
        result += directory; result += "index"; result += extension; return true;
    }
    if (info.name.empty() || !simple_relative_path_view(info.name)) return false;
    if (info.name.back() == '/') {
        result.reserve(directory.size() + info.name.size() + 5 + extension.size());
        result += directory; result += info.name; result += "index"; result += extension; return true;
    }
    result.reserve(directory.size() + info.name.size() + extension.size());
    result += directory; result += info.name; result += extension;
    return true;
}

std::string ProjectInfo::output_relative_fast(const TrackedInfo& info) const {
    std::string result;
    if (!output_relative_fast_into(info, result)) result.clear();
    return result;
}

bool ProjectInfo::output_relative_fast_into(const TrackedInfo& info, std::string& result) const {
    const std::string& directory = fast_output_dir_;
    if (directory.empty()) return false;
    const std::string& extension = info.output_ext_value().empty() ? config.output_ext : info.output_ext_value();
    result.clear();
    if (info.name == "/") {
        result.reserve(directory.size() + 5 + extension.size());
        result += directory; result += "index"; result += extension; return true;
    }
    if (info.name.empty() || !simple_relative_path_view(info.name)) return false;
    if (info.name.back() == '/') {
        result.reserve(directory.size() + info.name.size() + 5 + extension.size());
        result += directory; result += info.name; result += "index"; result += extension; return true;
    }
    result.reserve(directory.size() + info.name.size() + extension.size());
    result += directory; result += info.name; result += extension;
    return true;
}

std::string ProjectInfo::content_path_fast(const TrackedInfo& info) const {
    const std::string relative = content_relative_fast(info);
    return relative.empty() ? std::string{} : join_root_native(root, relative);
}

std::string ProjectInfo::output_path_fast(const TrackedInfo& info) const {
    const std::string relative = output_relative_fast(info);
    return relative.empty() ? std::string{} : join_root_native(root, relative);
}

std::string ProjectInfo::info_path_fast(const TrackedInfo& info) const {
    const std::string relative = output_relative_fast(info);
    if (relative.empty()) return {};
    std::string stem = relative;
    const std::string extension = info.output_ext_value().empty() ? config.output_ext : info.output_ext_value();
    if (stem.size() >= extension.size() && stem.compare(stem.size() - extension.size(), extension.size(), extension) == 0)
        stem.resize(stem.size() - extension.size());
    return join_root_native(root, ".nift/" + stem + ".info.json");
}
#endif

fs::path ProjectInfo::content_path(const TrackedInfo& info) const {
    return project_read::content_path_of(root, config, info);
}

fs::path ProjectInfo::output_path(const TrackedInfo& info) const {
    return project_read::output_path_of(root, config, info);
}

fs::path ProjectInfo::pagination_output_path(const TrackedInfo& info, std::size_t page) const {
    return project_read::pagination_output_path_of(root, config, info, page);
}

fs::path ProjectInfo::info_path(const TrackedInfo& info) const {
    const fs::path output = output_path(info).lexically_normal();
    fs::path relative_output_path = output.lexically_relative(root.lexically_normal());
    if (relative_output_path.empty()) relative_output_path = output;
    std::string relative_output = relative_output_path.generic_string();
    const std::string extension = info.output_ext_value().empty() ? config.output_ext : info.output_ext_value();
    if (relative_output.size() >= extension.size() &&
        relative_output.compare(relative_output.size() - extension.size(), extension.size(), extension) == 0)
        relative_output.resize(relative_output.size() - extension.size());
    return root / ".nift" / (relative_output + ".info.json");
}

std::string ProjectInfo::relative(const fs::path& path) const {
    return project_read::relative_of(root, path);
}

namespace {
void mem_stat(const char* phase) {
    static const bool enabled = [] {
        const char* value = std::getenv("NIFT_MEM_STATS");
        return value && *value && std::string(value) != "0";
    }();
    if (!enabled) return;
    (void)phase;
#ifndef _WIN32
    auto read_metric = [](const char* file, const char* key) -> long long {
        std::FILE* in = std::fopen(file, "r");
        if (!in) return -1;
        char line[256]{};
        long long value = -1;
        const std::size_t keylen = std::strlen(key);
        while (std::fgets(line, sizeof(line), in)) {
            if (std::strncmp(line, key, keylen) == 0) {
                const char* q = line + keylen;
                while (*q == ' ' || *q == '\t' || *q == ':') ++q;
                value = std::strtoll(q, nullptr, 10);
                break;
            }
        }
        std::fclose(in);
        return value;
    };
    const long long rss = read_metric("/proc/self/status", "VmRSS:");
    const long long hwm = read_metric("/proc/self/status", "VmHWM:");
    const long long anon = read_metric("/proc/self/smaps_rollup", "Anonymous:");
    const long long resident = read_metric("/proc/self/smaps_rollup", "Rss:");
    const long long shared_clean = read_metric("/proc/self/smaps_rollup", "Shared_Clean:");
    const long long private_clean = read_metric("/proc/self/smaps_rollup", "Private_Clean:");
    std::fprintf(stderr, "NIFT_MEM_STATS phase=%s rss_kib=%lld hwm_kib=%lld anon_kib=%lld file_kib=%lld resident_kib=%lld\n",
                 phase, rss, hwm, anon, shared_clean + private_clean, resident);
#endif
}
}
const std::string* ProjectInfo::read_shared_source(const fs::path& path) const {
    if (content_root_absent_ && !content_root_prefix_.empty()) {
#ifndef _WIN32
        const auto& path_text = path.native();
#else
        const std::string path_text = path.generic_string();
#endif
        if (path_text.size() >= content_root_prefix_.size() &&
            path_text.compare(0, content_root_prefix_.size(), content_root_prefix_) == 0) return nullptr;
    }
    const std::string key = build_cache_key(path, has_build_dependencies);
    const bool capture_status = config.incremental_mode == "hybrid" || config.incremental_mode == "hybrid-exp";
    if (has_build_dependencies) {
        // Keep an in-flight read from publishing old output bytes after a
        // producer has invalidated that identity at scheduler completion.
        std::lock_guard<std::mutex> lock(source_cache_mutex_);
        const auto existing = shared_source_cache_.find(key);
        if (existing != shared_source_cache_.end()) return existing->second.get();
        filesystem::DependencyStatus observed;
        if (capture_status) observed = filesystem::dependency_status(path);
        const auto read = filesystem::read_file_checked(path);
        if (!read) return nullptr;
        auto contents = std::make_unique<const std::string>(*read);
        const auto result = contents.get();
        if (capture_status) observed_source_statuses_.emplace(result, observed);
        shared_source_cache_.emplace(key, std::move(contents));
        return result;
    }
    {
        std::lock_guard<std::mutex> lock(source_cache_mutex_);
        const auto it = shared_source_cache_.find(key);
        if (it != shared_source_cache_.end()) return it->second.get();
    }

    // The read is the authority: nullptr for missing/unreadable/non-regular
    // (only successful reads are cached; the error path re-probes per render).
    // Do not convert a failed read into an empty file: that would silently
    // render unreadable content as empty instead of reporting it.
    // Pre-read metadata status is only needed by hybrid metadata
    // certification; retaining it for modified/hash builds duplicated one
    // DependencyStatus per unique source (the v4.23 full-build RSS regression).
    filesystem::DependencyStatus observed;
    if (capture_status) observed = filesystem::dependency_status(path);
    const auto read = filesystem::read_file_checked(path);
    if (!read.has_value()) return nullptr;
    auto contents = std::make_unique<const std::string>(*read);
    const std::string* result = contents.get();
    {
        std::lock_guard<std::mutex> lock(source_cache_mutex_);
        auto [it, inserted] = shared_source_cache_.emplace(key, std::move(contents));
        if (!inserted) result = it->second.get();
        else if (capture_status) observed_source_statuses_.emplace(result, observed);
    }
    return result;
}

std::uint64_t ProjectInfo::observed_source_hash(const std::string* bytes) const {
    std::lock_guard<std::mutex> lock(source_cache_mutex_);
    auto [it, inserted] = observed_source_hashes_.emplace(bytes, 0);
    if (inserted) it->second = filesystem::hash_bytes(*bytes);
    return it->second;
}

bool ProjectInfo::observed_source_status(const std::string* bytes, filesystem::DependencyStatus& status) const {
    std::lock_guard<std::mutex> lock(source_cache_mutex_);
    const auto it = observed_source_statuses_.find(bytes);
    if (it == observed_source_statuses_.end()) return false;
    status = it->second;
    return true;
}

std::shared_ptr<const json::Document> ProjectInfo::read_shared_json(const fs::path& path, std::string& error) const {
    const fs::path normalized = fs::absolute(path).lexically_normal();
    const std::string key = build_cache_key(normalized, has_build_dependencies);

    std::lock_guard<std::mutex> lock(json_cache_mutex_);
    const auto existing = shared_json_cache_.find(key);
    if (existing != shared_json_cache_.end()) return existing->second;

    if (!filesystem::path_exists(normalized)) {
        error = "JSON file does not exist";
        return {};
    }
    if (!filesystem::file_readable(normalized)) {
        error = "JSON file is not readable";
        return {};
    }

    const auto bytes = read_shared_source(normalized);
    if (!bytes) { error = "JSON file is not readable"; return {}; }
    const std::string& source = *bytes;
    auto document = std::make_shared<json::Document>();
    if (!nift_json::parse(source, *document, error)) return {};

    std::shared_ptr<const json::Document> immutable = document;
    shared_json_cache_.emplace(key, immutable);
    return immutable;
}

std::shared_ptr<const nift::RuntimeValue> ProjectInfo::read_shared_runtime_json(
    const fs::path& path, std::string& error) const {
    const fs::path normalized = fs::absolute(path).lexically_normal();
    const std::string key = build_cache_key(normalized, has_build_dependencies);
    std::lock_guard<std::mutex> lock(json_cache_mutex_);
    const auto existing = shared_runtime_json_cache_.find(key);
    if (existing != shared_runtime_json_cache_.end()) return existing->second;
    if (!filesystem::path_exists(normalized)) { error = "JSON file does not exist"; return {}; }
    if (!filesystem::file_readable(normalized)) { error = "JSON file is not readable"; return {}; }
    json::Document document;
    const auto bytes = read_shared_source(normalized);
    if (!bytes) { error = "JSON file is not readable"; return {}; }
    if (!nift_json::parse(*bytes, document, error)) return {};
    auto value = std::make_shared<const nift::RuntimeValue>(nift::runtime_from_json(std::move(document)));
    shared_runtime_json_cache_.emplace(key, value);
    return value;
}



namespace {
const char* sidecar_platform() {
#ifdef _WIN32
    return "windows-lexical-v1";
#else
    return "posix-lexical-v1";
#endif
}
std::string sidecar_hex(const std::string& bytes) {
    static constexpr char digits[]="0123456789abcdef";
    std::string result;result.reserve(bytes.size()*2);
    for(unsigned char c:bytes){result.push_back(digits[c>>4]);result.push_back(digits[c&15]);}
    return result;
}
bool sidecar_unhex(const std::string& hex, std::string& bytes) {
    if(hex.size()%2)return false;
    auto digit=[](char c)->int {if(c>='0'&&c<='9')return c-'0';if(c>='a'&&c<='f')return c-'a'+10;return -1;};
    bytes.clear();bytes.reserve(hex.size()/2);
    for(std::size_t i=0;i<hex.size();i+=2){int a=digit(hex[i]),b=digit(hex[i+1]);if(a<0||b<0)return false;bytes.push_back(static_cast<char>((a<<4)|b));}
    return true;
}
}
struct ProjectInfo::SidecarObservation {
    bool present=false;
    std::string bytes;
    std::set<std::string> declarations;
};
bool ProjectInfo::cached_user_dependencies_match(const TrackedInfo& info, const json::Document& document) const {
    if(!document.has("sidecar-state"))return false;
    const auto& state=document["sidecar-state"];
    if(!state.is_object()||!state.has("version")||!state["version"].is_number()||state["version"].num!=1||
       !state.has("platform")||!state["platform"].is_string()||state["platform"].string!=sidecar_platform()||
       !state.has("present")||!state["present"].is_bool()||!state.has("bytes-hex")||!state["bytes-hex"].is_string()||
       !state.has("declaration-indices")||!state["declaration-indices"].is_array())return false;
    const auto& edges=document["dependencies"].array;
    std::size_t previous=0;bool first=true;
    for(const auto& value:state["declaration-indices"].array){
        if(!value.is_number()||!std::isfinite(value.num)||value.num<0||std::floor(value.num)!=value.num||value.num>=edges.size())return false;
        const auto index=static_cast<std::size_t>(value.num);
        if(!first&&index<=previous)return false;
        first=false;previous=index;
        if(!edges[index].is_string()||edges[index].string==".nift/project.fingerprint"||edges[index].string==".nift/hierarchy.fingerprint")return false;
    }
    fs::path path=content_path(info);path.replace_extension(".deps.json");
    if(!state["present"].boolean)
        return state["bytes-hex"].string.empty()&&state["declaration-indices"].array.empty()&&!filesystem::path_exists(path);
    // Do not replace the existing readable/type/error pipeline with a new reader.
    if(!filesystem::path_exists(path)||!filesystem::file_readable(path))return false;
    const auto current=filesystem::read_file_checked(path);if(!current)return false;
    std::string previous_bytes;if(!sidecar_unhex(state["bytes-hex"].string,previous_bytes)||previous_bytes!=*current)return false;
    // A present certificate must include the sidecar's exact saved dependency edge.
    const auto name=relative(path);
    return std::any_of(edges.begin(),edges.end(),[&](const auto& edge){return edge.is_string()&&edge.string==name;});
}

bool ProjectInfo::load_user_dependencies(const TrackedInfo& info, std::set<std::string>& dependencies, BuildError* build_error, SidecarObservation* observation) const {
    if(observation)*observation=SidecarObservation{};
    if (content_root_absent_) return true;
#ifndef _WIN32
    const std::string fast_content = content_path_fast(info);
    if (!fast_content.empty()) {
        std::string deps_path = fast_content;
        const std::size_t slash = deps_path.find_last_of('/');
        const std::size_t dot = deps_path.find_last_of('.');
        if (dot != std::string::npos && (slash == std::string::npos || dot > slash)) deps_path.resize(dot);
        deps_path += ".deps.json";
        if (!filesystem::path_exists_native(deps_path.c_str())) return true;
    }
#endif
    fs::path path = content_path(info);
    path.replace_extension(".deps.json");
    if (!filesystem::path_exists(path)) return true;

    json::Document document;
    std::string error;
    std::string parsed_bytes;
    const bool exists=filesystem::path_exists(path);
    const bool readable=exists&&filesystem::file_readable(path);
    if(!exists)error="file does not exist";else if(!readable)error="file is not readable";
    if(readable)parsed_bytes=filesystem::read_file(path);
    const bool parsed=readable&&nift_json::parse(parsed_bytes,document,error);
    if (!parsed || !document.is_object() || !document.has("dependencies") || !document["dependencies"].is_array()) {
        if (build_error) *build_error = {info.name, path, 0, "invalid user dependencies JSON" + (error.empty() ? "" : ": " + error)};
        return false;
    }

    if(observation){observation->present=true;observation->bytes=parsed_bytes;}
    dependencies.insert(relative(path));
    for (const auto& value : document["dependencies"].array) {
        if (!value.is_string()) {
            if (build_error) *build_error = {info.name, path, 0, "'dependencies' array contains a non-string member"};
            return false;
        }
        const fs::path dependency_name(value.string);
        if (dependency_name.is_absolute() || filesystem::has_parent_component(value.string)) {
            if (build_error) *build_error = {info.name, path, 0, "dependency must be a project-relative path: " + value.string};
            return false;
        }
        if (!filesystem::path_exists(root / dependency_name)) {
            if (build_error) *build_error = {info.name, path, 0, "dependency does not exist: " + value.string};
            return false;
        }
        const auto normalized_name=relative((root / dependency_name).lexically_normal());
        dependencies.insert(normalized_name);
        if(observation)observation->declarations.insert(normalized_name);
    }
    return true;
}

std::uint64_t ProjectInfo::current_hash_cached(const fs::path& dependency) const {
    const std::string key = build_cache_key(dependency, has_build_dependencies);
    std::lock_guard<std::mutex> lock(hash_mutex_);
    auto it = current_hash_cache_.find(key);
    if (it != current_hash_cache_.end()) return it->second;
    if (hybrid_stats_enabled_) {
        const auto status = filesystem::dependency_status(dependency);
        hybrid_hash_files_.fetch_add(1, std::memory_order_relaxed);
        if (status.exists && !status.error)
            hybrid_hash_bytes_.fetch_add(status.size, std::memory_order_relaxed);
    }
    const auto value = filesystem::hash_path(dependency);
    current_hash_cache_.emplace(key, value);
    return value;
}

void ProjectInfo::invalidate_output_caches(const fs::path& output) {
    const auto key = build_cache_key(output, true);
    {
        std::lock_guard<std::mutex> lock(hash_mutex_);
        // A declared directory hash also changes when a descendant output changes.
        for (fs::path path(key); !path.empty();) {
            current_hash_cache_.erase(path.generic_string());
            const auto parent = path.parent_path();
            if (parent == path) break;
            path = parent;
        }
    }
    {
        std::lock_guard<std::mutex> lock(source_cache_mutex_);
        auto found = shared_source_cache_.find(key);
        if (found != shared_source_cache_.end()) {
            retired_sources_.push_back(std::move(found->second));
            shared_source_cache_.erase(found);
        }
    }
    {
        std::lock_guard<std::mutex> lock(json_cache_mutex_);
        shared_json_cache_.erase(key);
        shared_runtime_json_cache_.erase(key);
    }
}

std::string ProjectInfo::listing_fingerprint_cached(const std::string& key) const {
    {
        std::lock_guard<std::mutex> lock(listing_cache_mutex_);
        auto found = listing_cache_.find(key);
        if (found != listing_cache_.end()) return found->second;
    }
    // Computed outside the lock: a duplicate computation by another thread is
    // harmless (first insertion wins), a serialized directory walk is not.
    std::string fingerprint = nift::observe::listing_fingerprint(root, key);
    std::lock_guard<std::mutex> lock(listing_cache_mutex_);
    return listing_cache_.emplace(key, std::move(fingerprint)).first->second;
}

void ProjectInfo::reset_build_caches() {
    if(identity_reload_pending_)reload_identity_catalogue();
    { std::lock_guard<std::mutex> lock(outstanding_warning_mutex_); outstanding_warnings_.clear(); }
    {
        std::lock_guard<std::mutex> lock(listing_cache_mutex_);
        listing_cache_.clear();
    }
    {
        std::lock_guard<std::mutex> lock(hash_mutex_);
        current_hash_cache_.clear();
        refreshed_hashes_.clear();
    }
    {
        std::lock_guard<std::mutex> lock(source_cache_mutex_);
        shared_source_cache_.clear();
        observed_source_hashes_.clear();
        observed_source_statuses_.clear();
        retired_sources_.clear();
    }
    {
        std::lock_guard<std::mutex> lock(json_cache_mutex_);
        shared_json_cache_.clear();
        shared_runtime_json_cache_.clear();
    }
    invalidate_content_model();
}

filesystem::DependencyStatus ProjectInfo::cached_dependency_status(std::string_view relative_path, DependencyStatusCache* cache,
                                                                     bool stable_key) const {
    std::uint64_t cache_hash = 0;
    bool cache_it = false;
    if (cache) {
        if (const auto* found = cache->find_or_remember(relative_path, cache_hash, cache_it, stable_key)) return *found;
    }
    filesystem::DependencyStatus status;
    bool observed_simple = false;
#ifndef _WIN32
    // Keys from the validated, interned page-state cache are already
    // constrained to project-relative spellings; avoid re-validating every
    // path per page in the authoritative metadata hot path.
    observed_simple = stable_key
        ? (!relative_path.empty() && relative_path.front() != '/')
        : simple_relative_path_view(relative_path, true);
    if (observed_simple && relative_path.back() != '/') {
        std::string& full = nift::tls::owned<std::string>();
        full.clear();
        const std::string& root_native = root.native();
        full.reserve(root_native.size() + 1 + relative_path.size());
        full += root_native;
        if (full.empty() || full.back() != '/') full.push_back('/');
        full.append(relative_path.data(), relative_path.size());
        status = filesystem::dependency_status_native(full.c_str(), full.size());
    } else if (!relative_path.empty() && relative_path.front() == '/' &&
               relative_path.find("//") == std::string_view::npos) {
        std::string absolute(relative_path);
        status = filesystem::dependency_status_native(absolute.c_str(), absolute.size());
    } else
#endif
    {
        const fs::path path = (root / std::string(relative_path)).lexically_normal();
        status = filesystem::dependency_status(path);
    }
    if (cache && cache_it) cache->emplace_hashed(relative_path, status, cache_hash, observed_simple, stable_key);
    return status;
}

void ProjectInfo::refresh_hash_once(const fs::path& dependency, const std::uint64_t* known_hash) {
    const fs::path normalized = dependency.lexically_normal();
    const fs::path content_root = (root / config.content_dir).lexically_normal();
    const fs::path relative_to_content = normalized.lexically_relative(content_root);

    // Content files are normally unique to one tracked page, so remembering all
    // 10,000 of them merely to prove they are unique wastes memory. Shared
    // templates, partials and explicit dependencies still use the dedupe set.
    const bool is_content_file = !relative_to_content.empty() &&
                                 *relative_to_content.begin() != "..";
    if (!is_content_file) {
        const std::string key = build_cache_key(normalized, has_build_dependencies);
        std::lock_guard<std::mutex> lock(hash_mutex_);
        if (!refreshed_hashes_.insert(key).second) return;
    }
    if (known_hash) filesystem::write_stored_hash(root, normalized, *known_hash);
    else filesystem::write_stored_hash(root, normalized);
}

void ProjectInfo::reload_identity_catalogue() {
    identity_reload_pending_=false;
    identity_catalogue_.reset();
}
bool ProjectInfo::metadata_path_is_safe_prepared(unsigned id) const {
    // CP03: no containment for dependency paths (see metadata_path_is_safe).
    // An unreadable leaf still reports through the ordinary status check.
    return filesystem::dependency_leaf_native(identity_catalogue_->path(id)) != filesystem::NativeLeafState::Error;
}

// Runtime 2.0 CP03 (decision D-002): dependencies and requirements may live
// anywhere the user can read, including outside the project. Metadata paths are
// only status-checked (stat/hash), never written, so no containment is needed.
bool ProjectInfo::metadata_path_is_safe(const fs::path& normalized, const fs::path&) const {
    return !normalized.empty();
}

namespace {
// Metadata-filtered hybrid dependency fingerprints. Keep this separate from
// the established dependency-hashes format so hash/hybrid metadata and mode
// switches remain byte-compatible. Stamps follow the sorted dependencies array;
// hybrid-exp is a backwards-compatible alias for this implementation.
//
// Each stamp is a compact 96-bit fingerprint (16 base64url characters) of the
// dependency's metadata fields (mtime, size, ctime, device, inode). Metadata
// equality is a fast clean signal; a mismatch is reconciled by content hash.
// A legacy text stamp never equals a 16-character token, so old metadata is
// invalidated or refreshed safely on the first hybrid build after upgrade.
constexpr std::size_t kHybridStampChars = 16;
using HybridStampText = std::array<char, kHybridStampChars>;

std::uint64_t hybrid_mix64(std::uint64_t value) {
    value += 0x9e3779b97f4a7c15ull;
    value = (value ^ (value >> 30)) * 0xbf58476d1ce4e5b9ull;
    value = (value ^ (value >> 27)) * 0x94d049bb133111ebull;
    return value ^ (value >> 31);
}

HybridStampText encode_hybrid_stamp_text(const filesystem::DependencyStatus& status) {
    unsigned char fields[48];
    std::size_t offset = 0;
    auto put64 = [&](std::uint64_t value) { std::memcpy(fields + offset, &value, 8); offset += 8; };
    auto put32 = [&](std::uint32_t value) { std::memcpy(fields + offset, &value, 4); offset += 4; };
    put64(static_cast<std::uint64_t>(status.mtime.seconds));
    put32(status.mtime.nanoseconds);
    put64(status.size);
    put64(static_cast<std::uint64_t>(status.ctime.seconds));
    put32(status.ctime.nanoseconds);
    put64(status.device);
    put64(status.inode);
    // Version-2 safe stamps: v4.22 hybrid-exp values used a different domain
    // and are treated as a mismatch so they are re-verified once by content
    // hash before any metadata-only clean decision.
    constexpr std::uint64_t stamp_domain = 0x9e3779b97f4a7c15ull;
    std::uint64_t lane_a = hybrid_mix64(0x243f6a8885a308d3ull ^ stamp_domain);
    std::uint64_t lane_b = hybrid_mix64(0x13198a2e03707344ull + stamp_domain);
    for (std::size_t i = 0; i < offset; i += 8) {
        std::uint64_t word = 0;
        std::memcpy(&word, fields + i, 8);
        lane_a = hybrid_mix64(lane_a ^ word);
        lane_b = hybrid_mix64(lane_b + word + 0x9e3779b97f4a7c15ull);
    }
    unsigned char digest[12];
    for (std::size_t i = 0; i < 8; ++i) digest[i] = static_cast<unsigned char>(lane_a >> (8 * i));
    const std::uint32_t tail = static_cast<std::uint32_t>(lane_b ^ (lane_b >> 32) ^ (lane_a >> 17));
    for (std::size_t i = 0; i < 4; ++i) digest[8 + i] = static_cast<unsigned char>(tail >> (8 * i));
    static constexpr char alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    HybridStampText out{};
    for (std::size_t i = 0; i < 12; i += 3) {
        const std::uint32_t value = (static_cast<std::uint32_t>(digest[i]) << 16) |
                                    (static_cast<std::uint32_t>(digest[i + 1]) << 8) |
                                    static_cast<std::uint32_t>(digest[i + 2]);
        const std::size_t o = (i / 3) * 4;
        out[o] = alphabet[(value >> 18) & 63];
        out[o + 1] = alphabet[(value >> 12) & 63];
        out[o + 2] = alphabet[(value >> 6) & 63];
        out[o + 3] = alphabet[value & 63];
    }
    return out;
}

void append_hybrid_stamp_text(std::string& out, const HybridStampText& text) {
    out.append(text.data(), text.size());
}

HybridStampText unavailable_hybrid_stamp() {
    HybridStampText out{};
    out.fill('.');
    return out;
}

bool hybrid_stamp_segment_from_document(const json::Document& document, const std::string& name,
                                        std::string_view& out) {
    if (!document.has("dependencies") || !document["dependencies"].is_array()) return false;
    if (!document.has("hybrid-stamps") || !document["hybrid-stamps"].is_string()) return false;
    const std::string& blob = document["hybrid-stamps"].string;
    std::size_t cursor = 0;
    for (const auto& dependency : document["dependencies"].array) {
        if (!dependency.is_string()) return false;
        const auto separator = blob.find(';', cursor);
        const std::size_t end = separator == std::string::npos ? blob.size() : separator;
        if (dependency.string == name) {
            out = std::string_view(blob.data() + cursor, end - cursor);
            return true;
        }
        if (separator == std::string::npos) return false;
        cursor = separator + 1;
    }
    return false;
}

bool replace_json_string_field(std::string& text, const std::string& key, const std::string& value) {
    const std::string prefix = "\"" + key + "\": \"";
    const auto key_at = text.rfind(prefix);
    if (key_at == std::string::npos) return false;
    const std::size_t value_begin = key_at + prefix.size();
    std::size_t cursor = value_begin;
    while (cursor < text.size()) {
        if (text[cursor] == '\\') { cursor += 2; continue; }
        if (text[cursor] == '"') break;
        ++cursor;
    }
    if (cursor >= text.size()) return false;
    std::string escaped;
    json::Document::append_escaped_string(escaped, value);
    text.replace(value_begin, cursor - value_begin, escaped);
    return true;
}
} // namespace

thread_local const json::Document* hybrid_overlay_doc_for_thread = nullptr;
thread_local bool hybrid_overlay_applied_for_thread = false;

bool ProjectInfo::dependency_changed(const fs::path& dependency, const filesystem::DependencyStatus& status,
                                     const filesystem::DependencyStatus& page_info_status,
                                     const json::Document& document, const std::string& name,
                                     bool* hybrid_metadata_refresh,
                                     std::map<std::string, std::string>* verified_hybrid_stamps) const {
    if (!status.exists || status.error || !page_info_status.exists || page_info_status.error) return true;
    // v4.12 modified-mode rule: a dependency that is not older than the
    // page-info may have changed in the same timestamp tick, so rebuild
    // conservatively. Content hashes remain the hash/hybrid rule.
    if (config.incremental_mode == "modified") return status.mtime >= page_info_status.mtime;
    if (!document.has("dependency-hashes") || !document["dependency-hashes"].is_object()) return true;
    const auto& snapshots = document["dependency-hashes"];
    if (!snapshots.has(name) || !snapshots[name].is_string()) return true;
    const auto& value = snapshots[name].string;
    if (value.empty() || value.size() > 20 || value.find_first_not_of("0123456789") != std::string::npos) return true;
    if (config.incremental_mode == "hybrid" || config.incremental_mode == "hybrid-exp") {
        // Metadata-filtered hash verification. Metadata equality is a fast
        // clean signal; a metadata difference is reconciled by a fresh content
        // hash. Directory and special-file dependencies always compare hashes.
        if (!status.is_regular) return value != std::to_string(current_hash_cached(dependency));
        std::string_view stored;
        if (!hybrid_stamp_segment_from_document(document, name, stored)) return true;
        const HybridStampText current = encode_hybrid_stamp_text(status);
        if (stored.size() == current.size() &&
            std::equal(stored.begin(), stored.end(), current.begin())) {
            // Preserve the conservative same-tick race rule for an exactly
            // matching fingerprint from page-info metadata. Stamps supplied by
            // the hash-verified refresh overlay are already verified; skipping
            // the mtime-only check there preserves expensive no-rebuild
            // recovery after coarse-timestamp transfers/relocations.
            if (hybrid_overlay_doc_for_thread == &document && hybrid_overlay_applied_for_thread)
                return false;
            return status.mtime.seconds == page_info_status.mtime.seconds &&
                   status.mtime.nanoseconds == page_info_status.mtime.nanoseconds;
        }
        const auto before = filesystem::dependency_status(dependency);
        if (!before.exists || before.error || !before.is_regular) return true;
        if (hybrid_stats_enabled_) {
            hybrid_hash_files_.fetch_add(1, std::memory_order_relaxed);
            hybrid_hash_bytes_.fetch_add(before.size, std::memory_order_relaxed);
        }
        const auto current_hash = filesystem::hash_path(dependency);
        if (value != std::to_string(current_hash)) return true;
        const auto after = filesystem::dependency_status(dependency);
        if (!after.exists || after.error || !after.is_regular) return true;
        const HybridStampText verified = encode_hybrid_stamp_text(after);
        if (verified != encode_hybrid_stamp_text(before)) return true;
        if (hybrid_metadata_refresh) *hybrid_metadata_refresh = true;
        if (verified_hybrid_stamps)
            (*verified_hybrid_stamps)[name] = std::string(verified.data(), verified.size());
        return false;
    }
    return value != std::to_string(current_hash_cached(dependency));
}

namespace {
constexpr char kHybridOverlayMagicV1[16] = {'N','I','F','T','H','Y','O','V','1','\0','\0','\0','\0','\0','\0','\0'};
constexpr char kHybridOverlayMagicV2[16] = {'N','I','F','T','H','Y','O','V','2','\0','\0','\0','\0','\0','\0','\0'};
constexpr std::size_t kHybridOverlayHeaderSize = 24;
constexpr std::size_t kHybridRecordHeaderSize = 56;
constexpr std::uint32_t kHybridRecordMagic = 0x31525948u; // H Y R 1 (v1 legacy)
constexpr std::size_t kHybridV2PageFixed = 25;
static std::uint32_t hybrid_get32(const char* p, std::size_t at) { std::uint32_t v = 0; std::memcpy(&v, p + at, 4); return v; }
static std::uint64_t hybrid_get64(const char* p, std::size_t at) { std::uint64_t v = 0; std::memcpy(&v, p + at, 8); return v; }
static std::uint16_t hybrid_get16(const char* p, std::size_t at) { std::uint16_t v = 0; std::memcpy(&v, p + at, 2); return v; }
static void hybrid_put32(std::string& out, std::uint32_t v) { char b[4]; std::memcpy(b, &v, 4); out.append(b, 4); }
static void hybrid_put64(std::string& out, std::uint64_t v) { char b[8]; std::memcpy(b, &v, 8); out.append(b, 8); }
static void hybrid_put16(std::string& out, std::uint16_t v) { char b[2]; std::memcpy(b, &v, 2); out.append(b, 2); }

std::array<unsigned char, 16> hybrid_identity_parts(std::uint64_t size, std::int64_t mtime_sec,
                                                    std::uint32_t mtime_ns, std::int64_t ctime_sec,
                                                    std::uint32_t ctime_ns) {
    std::uint64_t a = 0x243f6a8885a308d3ull, b = 0x13198a2e03707344ull;
    auto mix = [&](std::uint64_t value) {
        a = hybrid_mix64(a ^ value);
        b = hybrid_mix64(b + value + 0x9e3779b97f4a7c15ull);
    };
    mix(size);
    mix(static_cast<std::uint64_t>(mtime_sec));
    mix(mtime_ns);
    mix(static_cast<std::uint64_t>(ctime_sec));
    mix(ctime_ns);
    std::array<unsigned char, 16> out{};
    for (std::size_t i = 0; i < 8; ++i) out[i] = static_cast<unsigned char>(a >> (8 * i));
    for (std::size_t i = 0; i < 8; ++i) out[8 + i] = static_cast<unsigned char>(b >> (8 * i));
    return out;
}
std::array<unsigned char, 16> hybrid_identity_of(const filesystem::DependencyStatus& status) {
    return hybrid_identity_parts(status.size, status.mtime.seconds, status.mtime.nanoseconds,
                                 status.ctime.seconds, status.ctime.nanoseconds);
}
bool hybrid_record_matches(const HybridRefreshRecord& rec, const filesystem::DependencyStatus& status) {
    if (!status.exists || status.error) return false;
    return rec.identity == hybrid_identity_of(status);
}
bool document_has_compact_hybrid_stamps(const json::Document& document) {
    if (!document.has("hybrid-stamps") || !document["hybrid-stamps"].is_string()) return false;
    const std::string& blob = document["hybrid-stamps"].string;
    std::size_t start = 0;
    while (start <= blob.size()) {
        const std::size_t end = blob.find(';', start);
        const std::size_t length = (end == std::string::npos ? blob.size() : end) - start;
        if (length != 16) return false;
        if (end == std::string::npos) break;
        start = end + 1;
    }
    return true;
}
void split_hybrid_stamps(const std::string& stamps, std::vector<std::string>& tokens) {
    tokens.clear();
    if (stamps.empty()) return;
    std::size_t start = 0;
    while (true) {
        const std::size_t end = stamps.find(';', start);
        tokens.emplace_back(stamps.substr(start, end == std::string::npos ? std::string::npos : end - start));
        if (end == std::string::npos) break;
        start = end + 1;
    }
}
std::string join_hybrid_stamps(const std::vector<std::string>& tokens) {
    std::string out;
    for (std::size_t i = 0; i < tokens.size(); ++i) {
        if (i) out.push_back(';');
        out += tokens[i];
    }
    return out;
}
std::string encode_hybrid_v2_stamp_entry(const std::string& token) {
    std::string out;
    out.push_back(static_cast<char>(1));
    hybrid_put16(out, static_cast<std::uint16_t>(token.size()));
    out += token;
    return out;
}
std::string encode_hybrid_v2_page_record(const std::string& name, const HybridRefreshRecord& rec,
                                         const std::vector<std::uint32_t>& ids) {
    std::string out;
    out.push_back(static_cast<char>(2));
    hybrid_put32(out, static_cast<std::uint32_t>(name.size()));
    hybrid_put32(out, static_cast<std::uint32_t>(ids.size()));
    out.append(reinterpret_cast<const char*>(rec.identity.data()), rec.identity.size());
    out += name;
    for (const auto id : ids) hybrid_put32(out, id);
    const std::uint64_t checksum = filesystem::hash_bytes(out);
    hybrid_put64(out, checksum);
    return out;
}
void append_hybrid_v2_record(std::string& out, const std::string& name, const HybridRefreshRecord& rec,
                             std::vector<std::string>& table,
                             std::unordered_map<std::string, std::uint32_t>& ids) {
    std::vector<std::string> tokens;
    split_hybrid_stamps(rec.stamps, tokens);
    std::vector<std::uint32_t> refs;
    refs.reserve(tokens.size());
    for (const auto& token : tokens) {
        if (token.empty()) { refs.push_back(0); continue; }
        auto found = ids.find(token);
        if (found == ids.end()) {
            const auto id = static_cast<std::uint32_t>(table.size());
            table.push_back(token);
            ids.emplace(token, id);
            out += encode_hybrid_v2_stamp_entry(token);
            refs.push_back(id);
        } else refs.push_back(found->second);
    }
    out += encode_hybrid_v2_page_record(name, rec, refs);
}
// Legacy v1 record decoding is retained so pre-v2 overlays upgrade safely.
bool decode_hybrid_v1_record_header(const std::string& data, std::size_t pos, std::size_t limit,
                                    std::uint32_t& nl, std::uint32_t& sl,
                                    HybridRefreshRecord& rec, std::size_t& body_start) {
    if (limit - pos < kHybridRecordHeaderSize) return false;
    const char* p = data.data() + pos;
    if (hybrid_get32(p, 0) != kHybridRecordMagic) return false;
    nl = hybrid_get32(p, 4); sl = hybrid_get32(p, 8);
    if (nl == 0 || nl > (1u << 20) || sl > (1u << 24)) return false;
    if (static_cast<std::size_t>(limit - pos - kHybridRecordHeaderSize) < static_cast<std::size_t>(nl) + sl + 8) return false;
    rec.identity = hybrid_identity_parts(hybrid_get64(p, 16), static_cast<std::int64_t>(hybrid_get64(p, 24)),
                                         hybrid_get32(p, 32), static_cast<std::int64_t>(hybrid_get64(p, 40)),
                                         hybrid_get32(p, 48));
    body_start = pos + kHybridRecordHeaderSize + nl;
    return true;
}
} // namespace

void ProjectInfo::ensure_hybrid_refresh_overlay_loaded_locked() const {
    if (hybrid_refresh_loaded_) return;
    hybrid_refresh_loaded_ = true;
    hybrid_refresh_records_.clear();
    hybrid_stamp_table_.assign(1, std::string{});
    hybrid_stamp_ids_.clear();
    hybrid_overlay_version_ = 0;
    auto bytes = filesystem::read_file_checked(root / ".nift/public/hybrid-refresh.bin");
    if (!bytes) return;
    if (bytes->size() < kHybridOverlayHeaderSize ||
        (std::memcmp(bytes->data(), kHybridOverlayMagicV1, 16) != 0 &&
         std::memcmp(bytes->data(), kHybridOverlayMagicV2, 16) != 0)) {
        hybrid_refresh_corrupt_ = true;
        return;
    }
    const std::uint32_t version = hybrid_get32(bytes->data(), 16);
    if (version == 1) {
        hybrid_overlay_version_ = 1;
        std::size_t pos = kHybridOverlayHeaderSize;
        while (pos + kHybridRecordHeaderSize <= bytes->size()) {
            std::uint32_t nl = 0, sl = 0; HybridRefreshRecord rec; std::size_t body = 0;
            if (!decode_hybrid_v1_record_header(*bytes, pos, bytes->size(), nl, sl, rec, body)) { hybrid_refresh_corrupt_ = true; break; }
            const std::size_t end = body + sl;
            const std::uint64_t stored = hybrid_get64(bytes->data(), end);
            if (filesystem::hash_bytes(std::string(bytes->data() + pos, end - pos)) != stored) { hybrid_refresh_corrupt_ = true; break; }
            rec.stamps.assign(bytes->data() + body, sl);
            const std::string key(bytes->data() + pos + kHybridRecordHeaderSize, nl);
            hybrid_refresh_records_[key] = std::move(rec);
            pos = end + 8;
        }
        if (pos != bytes->size()) hybrid_refresh_corrupt_ = true;
    } else if (version == 2) {
        hybrid_overlay_version_ = 2;
        const char* data = bytes->data();
        const std::size_t size = bytes->size();
        std::size_t pos = kHybridOverlayHeaderSize;
        while (pos < size) {
            const auto kind = static_cast<unsigned char>(data[pos]);
            if (kind == 1) {
                if (pos + 3 > size) { hybrid_refresh_corrupt_ = true; break; }
                const std::size_t len = hybrid_get16(data, pos + 1);
                if (len == 0 || len > 4096 || pos + 3 + len > size) { hybrid_refresh_corrupt_ = true; break; }
                std::string token(data + pos + 3, len);
                hybrid_stamp_table_.push_back(token);
                const auto id = static_cast<std::uint32_t>(hybrid_stamp_table_.size() - 1);
                hybrid_stamp_ids_.emplace(token, id);
                pos += 3 + len;
            } else if (kind == 2) {
                if (pos + kHybridV2PageFixed > size) { hybrid_refresh_corrupt_ = true; break; }
                const std::uint32_t nl = hybrid_get32(data, pos + 1);
                const std::uint32_t dc = hybrid_get32(data, pos + 5);
                if (nl == 0 || nl > (1u << 20) || dc > (1u << 20) ||
                    pos + kHybridV2PageFixed + nl > size) { hybrid_refresh_corrupt_ = true; break; }
                const std::uint64_t ids_bytes = static_cast<std::uint64_t>(dc) * 4;
                if (ids_bytes > size - (pos + kHybridV2PageFixed + nl) ||
                    size - (pos + kHybridV2PageFixed + nl + static_cast<std::size_t>(ids_bytes)) < 8) {
                    hybrid_refresh_corrupt_ = true; break;
                }
                const std::size_t record_end = pos + kHybridV2PageFixed + nl + static_cast<std::size_t>(ids_bytes);
                const std::uint64_t stored = hybrid_get64(data, record_end);
                if (filesystem::hash_bytes(std::string(data + pos, record_end - pos)) != stored) {
                    hybrid_refresh_corrupt_ = true; break;
                }
                HybridRefreshRecord rec;
                std::memcpy(rec.identity.data(), data + pos + 9, rec.identity.size());
                const std::string key(data + pos + kHybridV2PageFixed, nl);
                std::vector<std::string> tokens;
                tokens.reserve(dc);
                bool valid_ids = true;
                for (std::uint32_t i = 0; i < dc; ++i) {
                    const std::uint32_t id = hybrid_get32(data, pos + kHybridV2PageFixed + nl + static_cast<std::size_t>(i) * 4);
                    if (id >= hybrid_stamp_table_.size()) { valid_ids = false; break; }
                    tokens.push_back(hybrid_stamp_table_[id]);
                }
                if (!valid_ids) { hybrid_refresh_corrupt_ = true; break; }
                rec.stamps = join_hybrid_stamps(tokens);
                hybrid_refresh_records_[key] = std::move(rec);
                pos = record_end + 8;
            } else {
                hybrid_refresh_corrupt_ = true;
                break;
            }
        }
        if (pos != size) hybrid_refresh_corrupt_ = true;
    } else {
        hybrid_refresh_corrupt_ = true;
    }
}

void ProjectInfo::apply_hybrid_refresh_overlay(const std::string& name,
                                               const filesystem::DependencyStatus& status,
                                               json::Document& document) const {
    hybrid_overlay_doc_for_thread = &document;
    hybrid_overlay_applied_for_thread = false;
    std::lock_guard<std::mutex> lock(hybrid_refresh_mutex_);
    ensure_hybrid_refresh_overlay_loaded_locked();
    const auto found = hybrid_refresh_records_.find(name);
    if (found == hybrid_refresh_records_.end() || !hybrid_record_matches(found->second, status)) return;
    document["hybrid-stamps"] = json::Document(found->second.stamps);
    hybrid_overlay_applied_for_thread = true;
}

void ProjectInfo::queue_hybrid_refresh(const std::string& name,
                                       const filesystem::DependencyStatus& status,
                                       const json::Document& document,
                                       DependencyStatusCache* cache,
                                       const std::map<std::string, std::string>* verified_hybrid_stamps) const {
    (void)cache;
    HybridRefreshRecord rec;
    rec.identity = hybrid_identity_of(status);
    const HybridStampText unavailable = unavailable_hybrid_stamp();
    if (document.has("dependencies") && document["dependencies"].is_array()) {
        bool first = true;
        for (const auto& dependency : document["dependencies"].array) {
            if (!dependency.is_string()) continue;
            if (!first) rec.stamps.push_back(';');
            first = false;
            std::string token(unavailable.data(), unavailable.size());
            if (verified_hybrid_stamps) {
                const auto verified = verified_hybrid_stamps->find(dependency.string);
                if (verified != verified_hybrid_stamps->end()) token = verified->second;
            }
            if (token == std::string(unavailable.data(), unavailable.size())) {
                std::string_view existing;
                if (hybrid_stamp_segment_from_document(document, dependency.string, existing) &&
                    existing.size() == unavailable.size())
                    token.assign(existing.data(), existing.size());
            }
            rec.stamps.append(token);
        }
    }
    std::lock_guard<std::mutex> lock(hybrid_refresh_mutex_);
    ensure_hybrid_refresh_overlay_loaded_locked();
    hybrid_refresh_records_[name] = rec;
    if (hybrid_stats_enabled_) {
        std::vector<std::string> tokens;
        split_hybrid_stamps(rec.stamps, tokens);
        const std::size_t encoded = 33 + name.size() + tokens.size() * 4;
        hybrid_metadata_refreshes_.fetch_add(1, std::memory_order_relaxed);
        hybrid_metadata_bytes_.fetch_add(encoded, std::memory_order_relaxed);
    }
    hybrid_refresh_pending_.emplace_back(name, std::move(rec));
}

void ProjectInfo::flush_hybrid_refresh_overlay() const {
    std::lock_guard<std::mutex> lock(hybrid_refresh_mutex_);
    if (hybrid_refresh_pending_.empty()) return;
    ensure_hybrid_refresh_overlay_loaded_locked();
    const fs::path path = root / ".nift/public/hybrid-refresh.bin";
    std::size_t max_bytes = 4u << 20;
    if (const char* env = std::getenv("NIFT_HYBRID_OVERLAY_MAX_BYTES"); env && *env) {
        char* end = nullptr; const unsigned long long parsed = std::strtoull(env, &end, 10);
        if (end && *end == '\0' && parsed >= 4096 && parsed <= (1ull << 30)) max_bytes = static_cast<std::size_t>(parsed);
    }
    std::error_code ec;
    const auto existing_size = fs::exists(path, ec) ? static_cast<std::size_t>(fs::file_size(path, ec)) : 0;
    std::string pending;
    if (hybrid_overlay_version_ == 2 && !hybrid_refresh_corrupt_ && !ec && existing_size > 0) {
        // Append new stamp-table entries and page records referencing them.
        for (const auto& [name, rec] : hybrid_refresh_pending_)
            append_hybrid_v2_record(pending, name, rec, hybrid_stamp_table_, hybrid_stamp_ids_);
    }
    bool append = hybrid_overlay_version_ == 2 && !hybrid_refresh_corrupt_ && !ec &&
                  existing_size > 0 && existing_size + pending.size() <= max_bytes;
    if (append) {
        const std::string native_path = path.string();
        std::FILE* file = std::fopen(native_path.c_str(), "ab");
        if (file) {
            const bool ok = std::fwrite(pending.data(), 1, pending.size(), file) == pending.size();
            std::fclose(file);
            if (!ok) append = false;
        } else append = false;
    }
    if (!append) {
        // Compact to one latest record per page name in v2 format, atomically
        // replacing the log. This also upgrades v1/corrupt/oversized overlays.
        hybrid_stamp_table_.assign(1, std::string{});
        hybrid_stamp_ids_.clear();
        std::string compact(kHybridOverlayHeaderSize, '\0');
        std::memcpy(compact.data(), kHybridOverlayMagicV2, 16);
        const std::uint32_t version = 2;
        std::memcpy(compact.data() + 16, &version, 4);
        std::vector<std::string> names;
        names.reserve(hybrid_refresh_records_.size());
        for (const auto& [name, _] : hybrid_refresh_records_) names.push_back(name);
        std::sort(names.begin(), names.end());
        for (const auto& name : names)
            append_hybrid_v2_record(compact, name, hybrid_refresh_records_[name],
                                    hybrid_stamp_table_, hybrid_stamp_ids_);
        const fs::path temp = root / ".nift/public/hybrid-refresh.bin.tmp";
        if (filesystem::write_file(temp, compact)) {
            fs::rename(temp, path, ec);
            if (ec) fs::remove(temp, ec);
            else { hybrid_overlay_version_ = 2; }
        }
    }
    hybrid_refresh_pending_.clear();
    hybrid_refresh_corrupt_ = false;
}

bool ProjectInfo::refresh_hybrid_metadata(const fs::path& page_info_path,
                                          const std::map<std::string, std::string>* verified_hybrid_stamps) const {
    auto bytes = filesystem::read_file_checked(page_info_path);
    if (!bytes) return false;
    json::Document document;
    std::string parse_error;
    if (!nift_json::parse(*bytes, document, parse_error) || !document.is_object() ||
        !document.has("dependencies") || !document["dependencies"].is_array()) return false;
    std::string stamps;
    const HybridStampText unavailable = unavailable_hybrid_stamp();
    bool first = true;
    for (const auto& dependency : document["dependencies"].array) {
        if (!dependency.is_string()) return false;
        if (!first) stamps.push_back(';');
        first = false;
        std::string token(unavailable.data(), unavailable.size());
        if (verified_hybrid_stamps) {
            const auto verified = verified_hybrid_stamps->find(dependency.string);
            if (verified != verified_hybrid_stamps->end()) token = verified->second;
        }
        if (token == std::string(unavailable.data(), unavailable.size())) {
            std::string_view existing;
            if (hybrid_stamp_segment_from_document(document, dependency.string, existing) &&
                existing.size() == unavailable.size())
                token.assign(existing.data(), existing.size());
        }
        stamps.append(token);
    }
    std::string updated = *bytes;
    if (!replace_json_string_field(updated, "hybrid-stamps", stamps)) return false;
    const bool written = filesystem::write_readonly_file(page_info_path, updated,
        fs::perms::owner_read | fs::perms::group_read | fs::perms::others_read, !partial_tracked_);
    if (written && hybrid_stats_enabled_) {
        hybrid_metadata_refreshes_.fetch_add(1, std::memory_order_relaxed);
        hybrid_metadata_bytes_.fetch_add(updated.size(), std::memory_order_relaxed);
    }
    return written;
}

void ProjectInfo::print_hybrid_stats() const {
    if (!hybrid_stats_enabled_) return;
    flush_hybrid_refresh_overlay();
    std::lock_guard<std::mutex> lock(console::output_mutex);
    std::cerr << "NIFT_HYBRID_STATS hashes=" << hybrid_hash_files_.load(std::memory_order_relaxed)
              << " bytes=" << hybrid_hash_bytes_.load(std::memory_order_relaxed)
              << " metadata-refreshes=" << hybrid_metadata_refreshes_.load(std::memory_order_relaxed)
              << " metadata-bytes=" << hybrid_metadata_bytes_.load(std::memory_order_relaxed) << "\n";
}


namespace {
struct FastPageInfo {
    std::string_view name, title, template_path, content_rel, output_rel;
    std::string_view pagination_template, pagination_separator;
    std::string_view old_hooks, project_fingerprint, hierarchy_fingerprint, template_engine;
    bool minify = false;
    double minify_version = 0;
    bool pagination = false;
    double pagination_items = 0;
    double pagination_pages = 0;
    bool has_unknown_values = false;
    double unknown_values = 0;
    std::vector<std::string_view> site_warnings;
    std::vector<std::string_view> dependencies, reqs, absent;
    std::vector<std::pair<std::string_view, std::string_view>> dependency_hashes;
    std::string_view hybrid_stamps;
    bool has_dependency_hashes = false;
    bool has_hybrid_stamps = false;
    std::optional<std::string_view> platform, environment_snapshot;
    bool has_sidecar_state = false;
    bool sidecar_known_absent = false;
    std::string_view sidecar_platform_value;

    void reset() {
        name = {}; title = {}; template_path = {}; content_rel = {}; output_rel = {};
        pagination_template = {}; pagination_separator = {};
        old_hooks = {}; project_fingerprint = {}; hierarchy_fingerprint = {}; template_engine = {};
        minify = false; minify_version = 0; pagination = false; pagination_items = 0; pagination_pages = 0;
        has_unknown_values = false; unknown_values = 0;
        site_warnings.clear(); dependencies.clear(); reqs.clear(); absent.clear();
        dependency_hashes.clear(); hybrid_stamps = {};
        has_dependency_hashes = false; has_hybrid_stamps = false;
        platform.reset(); environment_snapshot.reset();
        has_sidecar_state = false;
        sidecar_known_absent = false;
        sidecar_platform_value = {};
    }
};

class FastJson {
public:
    explicit FastJson(std::string_view input) : s_(input) {}
    bool parse_page(FastPageInfo& out) {
        out.reset();
        skip_ws();
        if (!consume('{')) return false;
        skip_ws();
        if (consume('}')) return false;
        bool seen_name = false, seen_title = false, seen_template = false, seen_content = false, seen_output = false;
        bool seen_minify = false, seen_minify_version = false, seen_pagination = false;
        bool seen_items = false, seen_pagination_template = false, seen_pagination_separator = false, seen_pagination_pages = false;
        bool seen_dependencies = false, seen_reqs = false;
        while (true) {
            skip_ws();
            std::string_view key;
            if (!parse_view(key) || !consume(':')) return false;
            skip_ws();
            if (key == "name") { if (!parse_view(out.name)) return false; seen_name = true; }
            else if (key == "title") { if (!parse_view(out.title)) return false; seen_title = true; }
            else if (key == "template") { if (!parse_view(out.template_path)) return false; seen_template = true; }
            else if (key == "content") { if (!parse_view(out.content_rel)) return false; seen_content = true; }
            else if (key == "output") { if (!parse_view(out.output_rel)) return false; seen_output = true; }
            else if (key == "minify") { if (!parse_bool(out.minify)) return false; seen_minify = true; }
            else if (key == "minify-version") { if (!parse_number(out.minify_version)) return false; seen_minify_version = true; }
            else if (key == "pagination") { if (!parse_bool(out.pagination)) return false; seen_pagination = true; }
            else if (key == "pagination-items-per-page") { if (!parse_number(out.pagination_items)) return false; seen_items = true; }
            else if (key == "pagination-template") { if (!parse_view(out.pagination_template)) return false; seen_pagination_template = true; }
            else if (key == "pagination-separator") { if (!parse_view(out.pagination_separator)) return false; seen_pagination_separator = true; }
            else if (key == "pagination-pages") { if (!parse_number(out.pagination_pages)) return false; seen_pagination_pages = true; }
            else if (key == "build-hooks") { if (!parse_view(out.old_hooks)) return false; }
            else if (key == "project-fingerprint") { if (!parse_view(out.project_fingerprint)) return false; }
            else if (key == "hierarchy-fingerprint") { if (!parse_view(out.hierarchy_fingerprint)) return false; }
            else if (key == "template-engine") { if (!parse_view(out.template_engine)) return false; }
            else if (key == "dependencies") { if (!parse_view_array(out.dependencies)) return false; seen_dependencies = true; }
            else if (key == "reqs") { if (!parse_view_array(out.reqs)) return false; seen_reqs = true; }
            else if (key == "dependency-hashes") { if (!parse_view_map(out.dependency_hashes)) return false; out.has_dependency_hashes = true; }
            else if (key == "hybrid-stamps") { if (!parse_view(out.hybrid_stamps)) return false; out.has_hybrid_stamps = true; }
            else if (key == "site-unknown-values") { if (!parse_number(out.unknown_values)) return false; out.has_unknown_values = true; }
            else if (key == "site-warnings") { if (!parse_view_array(out.site_warnings)) return false; }
            else if (key == "absent") { if (!parse_view_array(out.absent)) return false; }
            else if (key == "platform") { std::string_view v; if (!parse_view(v)) return false; out.platform = v; }
            else if (key == "environment-snapshot") { std::string_view v; if (!parse_view(v)) return false; out.environment_snapshot = v; }
            else if (key == "kinds" || key == "unreadable" || key == "listings" || key == "environment") {
                // Presence requires observation checks; fall back to the full JSON path.
                return false;
            }
            else if (key == "sidecar-state") { out.has_sidecar_state = true; if (!parse_sidecar_state(out)) return false; }
            else { if (!skip_value(0)) return false; }
            skip_ws();
            if (consume('}')) break;
            if (!consume(',')) return false;
        }
        skip_ws();
        if (p_ != s_.size()) return false;
        return seen_name && seen_title && seen_template && seen_content && seen_output &&
               seen_minify && seen_minify_version && seen_pagination && seen_items &&
               seen_pagination_template && seen_pagination_separator && seen_pagination_pages &&
               seen_dependencies && seen_reqs;
    }
private:
    std::string_view s_;
    std::size_t p_ = 0;

    void skip_ws() {
        while (p_ < s_.size() && (s_[p_] == ' ' || s_[p_] == '\n' || s_[p_] == '\r' || s_[p_] == '\t')) ++p_;
    }
    bool consume(char c) {
        if (p_ < s_.size() && s_[p_] == c) { ++p_; return true; }
        return false;
    }
    bool literal(std::string_view text) {
        if (s_.substr(p_, text.size()) != text) return false;
        p_ += text.size();
        return true;
    }
    bool parse_bool(bool& out) {
        if (literal("true")) { out = true; return true; }
        if (literal("false")) { out = false; return true; }
        return false;
    }
    bool parse_number(double& out) {
        const std::size_t start = p_;
        bool negative = false;
        if (p_ < s_.size() && s_[p_] == '-') { negative = true; ++p_; }
        if (p_ >= s_.size()) return false;
        double value = 0;
        if (s_[p_] == '0') ++p_;
        else if (s_[p_] >= '1' && s_[p_] <= '9') {
            while (p_ < s_.size() && s_[p_] >= '0' && s_[p_] <= '9') {
                value = value * 10.0 + static_cast<double>(s_[p_] - '0');
                ++p_;
            }
        } else return false;
        if (p_ < s_.size() && s_[p_] == '.') {
            ++p_; const std::size_t digits = p_;
            double scale = 0.1;
            while (p_ < s_.size() && s_[p_] >= '0' && s_[p_] <= '9') {
                value += static_cast<double>(s_[p_] - '0') * scale;
                scale *= 0.1;
                ++p_;
            }
            if (p_ == digits) return false;
        }
        if (p_ < s_.size() && (s_[p_] == 'e' || s_[p_] == 'E')) {
            ++p_;
            bool exp_negative = false;
            if (p_ < s_.size() && (s_[p_] == '+' || s_[p_] == '-')) { exp_negative = s_[p_] == '-'; ++p_; }
            const std::size_t digits = p_;
            int exponent = 0;
            while (p_ < s_.size() && s_[p_] >= '0' && s_[p_] <= '9') {
                if (exponent < 100000) exponent = exponent * 10 + (s_[p_] - '0');
                ++p_;
            }
            if (p_ == digits) return false;
            if (exp_negative) exponent = -exponent;
            if (exponent > 400) value = std::numeric_limits<double>::infinity();
            else if (exponent < -400) value = 0;
            else value *= std::pow(10.0, exponent);
        }
        if (negative) value = -value;
        if (!std::isfinite(value)) return false;
        (void)start;
        out = value;
        return true;
    }
    // View parser: strings with JSON escapes fall back to the full parser.
    bool parse_view(std::string_view& out) {
        skip_ws();
        if (!consume('"')) return false;
        const std::size_t start = p_;
        while (p_ < s_.size()) {
            const unsigned char c = static_cast<unsigned char>(s_[p_]);
            if (c == '"') { out = s_.substr(start, p_ - start); ++p_; return true; }
            if (c == '\\' || c < 0x20) return false;
            ++p_;
        }
        return false;
    }
    bool parse_view_map(std::vector<std::pair<std::string_view, std::string_view>>& out) {
        skip_ws();
        if (!consume('{')) return false;
        skip_ws();
        out.clear();
        if (consume('}')) return true;
        while (true) {
            std::string_view key, value;
            if (!parse_view(key)) return false;
            for (const auto& existing : out)
                if (existing.first == key) return false;
            skip_ws();
            if (!consume(':')) return false;
            if (!parse_view(value)) return false;
            out.emplace_back(key, value);
            skip_ws();
            if (consume('}')) return true;
            if (!consume(',')) return false;
            skip_ws();
        }
    }
    bool parse_view_array(std::vector<std::string_view>& out) {
        skip_ws();
        if (!consume('[')) return false;
        skip_ws();
        out.clear();
        if (consume(']')) return true;
        while (true) {
            std::string_view value;
            if (!parse_view(value)) return false;
            out.push_back(value);
            skip_ws();
            if (consume(']')) return true;
            if (!consume(',')) return false;
            skip_ws();
        }
    }
    bool parse_sidecar_state(FastPageInfo& out) {
        skip_ws();
        if (!consume('{')) return false;
        skip_ws();
        if (consume('}')) return false;
        double version = 0; bool present = false; bool have_present = false; bool have_bytes = false; bool bytes_empty = false; bool have_decls = false; bool decls_empty = false; bool have_version = false; bool have_platform = false;
        while (true) {
            std::string_view key;
            if (!parse_view(key) || !consume(':')) return false;
            skip_ws();
            if (key == "version") { if (!parse_number(version)) return false; have_version = true; }
            else if (key == "platform") { if (!parse_view(out.sidecar_platform_value)) return false; have_platform = true; }
            else if (key == "present") { if (!parse_bool(present)) return false; have_present = true; }
            else if (key == "bytes-hex") { std::string_view hex; if (!parse_view(hex)) return false; have_bytes = true; bytes_empty = hex.empty(); }
            else if (key == "declaration-indices") {
                skip_ws();
                if (!consume('[')) return false;
                skip_ws();
                if (consume(']')) { have_decls = true; decls_empty = true; }
                else return false; // non-empty arrays or complex values use the full JSON path
            }
            else return false;
            skip_ws();
            if (consume('}')) break;
            if (!consume(',')) return false;
        }
        if (!have_version || version != 1 || !have_platform || !have_present || !have_bytes || !have_decls) return false;
        out.sidecar_known_absent = !present && bytes_empty && decls_empty;
        return true;
    }
    bool skip_string() {
        if (!consume('"')) return false;
        while (p_ < s_.size()) {
            const unsigned char c = static_cast<unsigned char>(s_[p_++]);
            if (c == '"') return true;
            if (c == '\\') {
                if (p_ >= s_.size()) return false;
                const char e = s_[p_++];
                if (e == 'u') {
                    auto hex4 = [&](unsigned& cp) -> bool {
                        if (p_ + 4 > s_.size()) return false;
                        cp = 0;
                        for (int i = 0; i < 4; ++i) {
                            const char h = s_[p_++];
                            int d = -1;
                            if (h >= '0' && h <= '9') d = h - '0';
                            else if (h >= 'a' && h <= 'f') d = h - 'a' + 10;
                            else if (h >= 'A' && h <= 'F') d = h - 'A' + 10;
                            if (d < 0) return false;
                            cp = (cp << 4) | static_cast<unsigned>(d);
                        }
                        return true;
                    };
                    unsigned cp = 0;
                    if (!hex4(cp)) return false;
                    if (cp >= 0xD800 && cp <= 0xDBFF) {
                        if (p_ + 2 > s_.size() || s_[p_] != '\\' || s_[p_ + 1] != 'u') return false;
                        p_ += 2;
                        unsigned low = 0;
                        if (!hex4(low) || low < 0xDC00 || low > 0xDFFF) return false;
                    } else if (cp >= 0xDC00 && cp <= 0xDFFF) return false;
                }
                else if (e != '"' && e != '\\' && e != '/' && e != 'b' && e != 'f' && e != 'n' && e != 'r' && e != 't') return false;
            } else if (c < 0x20) return false;
        }
        return false;
    }
    bool skip_value(int depth) {
        if (depth > 64) return false;
        skip_ws();
        if (p_ >= s_.size()) return false;
        const char c = s_[p_];
        if (c == '"') return skip_string();
        if (c == '{') {
            ++p_; skip_ws(); if (consume('}')) return true;
            while (true) {
                skip_ws();
                if (!skip_string() || !consume(':')) return false;
                if (!skip_value(depth + 1)) return false;
                skip_ws(); if (consume('}')) return true;
                if (!consume(',')) return false;
            }
        }
        if (c == '[') {
            ++p_; skip_ws(); if (consume(']')) return true;
            while (true) {
                if (!skip_value(depth + 1)) return false;
                skip_ws(); if (consume(']')) return true;
                if (!consume(',')) return false;
            }
        }
        if (c == 't') return literal("true");
        if (c == 'f') return literal("false");
        if (c == 'n') return literal("null");
        double ignored = 0;
        return parse_number(ignored);
    }
};
[[maybe_unused]] bool parse_page_info_fast(std::string_view bytes, FastPageInfo& out) {
    FastJson parser(bytes);
    return parser.parse_page(out);
}
}
namespace {
}

bool ProjectInfo::compact_record_eligible(const TrackedInfo& info,
                                         const std::set<std::string>& dependencies,
                                         const std::set<std::string>& reqs,
                                         const SidecarObservation* observation,
                                         const ReadObservations* observed,
                                         const PageSiteRecord* site) const {
    bool eligible = !info.paginate_value().has_value() &&
                    observation && !observation->present && observation->bytes.empty() && observation->declarations.empty() &&
                    site && site->warnings.empty() && site->unknown_values == 0 &&
                    dependencies.size() <= 65535 && reqs.size() <= (1u << 24);
    if (observed) {
        if (!observed->listings.empty() || !observed->kinds.empty() || !observed->env.empty() ||
            !observed->unreadable.empty() || observed->environment_snapshot || observed->platform.has_value()) eligible = false;
    }
    if (eligible) {
        for (const auto& dep : dependencies) {
            if (dep == ".nift/project.fingerprint" || dep == ".nift/hierarchy.fingerprint" || dep.size() > (1u << 20)) { eligible = false; break; }
        }
    }
    if (eligible) {
        for (const auto& value : reqs) if (value.size() > (1u << 20)) { eligible = false; break; }
    }
    const std::set<std::string>* absent_values = observed ? &observed->absent : nullptr;
    if (eligible && absent_values) {
        if (absent_values->size() > (1u << 24)) eligible = false;
        else for (const auto& value : *absent_values) if (value.size() > (1u << 20)) { eligible = false; break; }
    }
    return eligible;
}

bool ProjectInfo::append_pack_record(const TrackedInfo& info, const std::string& bytes,
                                     const std::set<std::string>& dependencies, const std::set<std::string>& reqs,
                                     const std::string& content_rel, const std::string& output_rel,
                                     bool effective_minify, const SidecarObservation* observation,
                                     const ReadObservations* observed, const PageSiteRecord* site,
                                     const filesystem::DependencyStatus* mtime_status) const {
    if (!tls_active_pack_shard || tls_active_pack_shard->project != this || !info_pack_enabled()) return true;
    ActivePackShard& shard = *tls_active_pack_shard;
    if (!shard.ensure_open()) return false;
    filesystem::DependencyStatus status;
    if (mtime_status) status = *mtime_status;
    else {
#ifndef _WIN32
        const std::string fast_info = info_path_fast(info);
        if (!fast_info.empty()) status = filesystem::dependency_status_native(fast_info.c_str());
        else status = filesystem::dependency_status(info_path(info));
#else
        status = filesystem::dependency_status(info_path(info));
#endif
    }
    if (!status.exists || status.error) return true;
    const std::string hooks_signature = build_script_signature(info);
    const bool eligible = compact_record_eligible(info, dependencies, reqs, observation, observed, site);
    const std::set<std::string>* absent_values = observed ? &observed->absent : nullptr;
    if (info.name.empty() || info.name.size() > (1u << 20) || bytes.size() > static_cast<std::size_t>(std::numeric_limits<std::uint32_t>::max())) return true;
    RawRecordHeader header{};
    header.name_length = static_cast<std::uint32_t>(info.name.size());
    header.flags = eligible ? CompactCache::kGenericHash : CompactCache::kComplex;
    header.mtime_seconds = status.mtime.seconds;
    header.mtime_nanoseconds = status.mtime.nanoseconds;
    header.info_size = static_cast<std::uint32_t>(bytes.size());
    if (eligible) {
        header.tracked_hash = compact_tracked_hash(config, info, content_rel, output_rel, effective_minify, true);
        header.hooks_hash = compact_hooks_hash(hooks_signature, true);
        header.dep_count = static_cast<std::uint32_t>(dependencies.size());
        header.req_count = static_cast<std::uint32_t>(reqs.size());
        header.absent_count = static_cast<std::uint32_t>(absent_values ? absent_values->size() : 0);
    }
    std::string raw;
    raw.resize(sizeof(header));
    std::memcpy(raw.data(), &header, sizeof(header));
    raw.append(info.name);
    if (eligible) {
        auto append_strings = [&](const auto& values) {
            for (const auto& value : values) {
                const std::uint32_t length = static_cast<std::uint32_t>(value.size());
                raw.append(reinterpret_cast<const char*>(&length), sizeof(length));
                raw.append(value);
            }
        };
        append_strings(dependencies);
        append_strings(reqs);
        if (absent_values) append_strings(*absent_values);
    }
    if (std::fwrite(raw.data(), 1, raw.size(), shard.file) != raw.size()) { shard.close(); return false; }
    shard.wrote = true;
    return true;
}

bool ProjectInfo::content_parent_skip_user_dependencies(std::string_view parent, DependencyStatusCache* cache) const {
    if (cache && cache->last_content_parent_valid && cache->last_content_parent == parent)
        return cache->last_content_skip;
    bool skip = false;
    const std::string key(parent);
    const auto found_parent = dir_snapshot_.find(key);
    if (found_parent != dir_snapshot_.end()) {
        const auto status = cached_dependency_status(key, cache);
        if (dependency_mtime_matches(status, found_parent->second.first, found_parent->second.second)) skip = true;
        else record_dir_snapshot_mismatch(key);
    } else {
        const auto status = cached_dependency_status(key, cache);
        const bool absent_parent = !status.exists && (!status.error ||
            status.error.value() == ENOENT || status.error.value() == ENOTDIR);
        if (absent_parent) skip = true;
        else record_dir_snapshot_mismatch(key);
    }
    if (cache) {
        cache->last_content_parent.assign(parent);
        cache->last_content_parent_valid = true;
        cache->last_content_skip = skip;
    }
    return skip;
}

bool ProjectInfo::output_parent_checked(std::string_view parent, DependencyStatusCache* cache) const {
    if (cache && cache->last_output_parent_valid && cache->last_output_parent == parent)
        return cache->last_output_checked;
    bool checked = false;
    const std::string key(parent);
    const auto found = dir_snapshot_.find(key);
    if (found != dir_snapshot_.end()) {
        const auto status = cached_dependency_status(key, cache);
        if (dependency_mtime_matches(status, found->second.first, found->second.second)) checked = true;
        else record_dir_snapshot_mismatch(key);
    } else record_dir_snapshot_mismatch(key);
    if (cache) {
        cache->last_output_parent.assign(parent);
        cache->last_output_parent_valid = true;
        cache->last_output_checked = checked;
    }
    return checked;
}

std::optional<std::vector<std::string>> ProjectInfo::authoritative_page_reasons(
    const TrackedInfo& info, const std::string& content_rel, const std::string& output_rel,
    DependencyStatusCache* cache, bool) const {
    if (!authoritative_metadata_) return std::nullopt;
    if (!compact_cache_ || !compact_cache_->authoritative) {
        return std::vector<std::string>{"consolidated page build metadata is missing or corrupt"};
    }
    const CompactCache& cc = *compact_cache_;
    CompactCache::Entry entry;
    const auto appended = cc.append_entries.empty() ? cc.append_entries.end() : cc.append_entries.find(info.name);
    if (appended != cc.append_entries.end()) {
        if ((appended->second.flags & CompactCache::kComplex) != 0) return std::nullopt;
        entry.raw = &appended->second;
    } else {
        const CompactCache::Record* record = nullptr;
        if (cc.aligned) {
            if (info.order < cc.header.tracked_count) record = &cc.records[info.order];
        } else {
            std::uint32_t record_index = 0;
            if (cc.find_record_by_name(info.name, record_index)) record = &cc.records[record_index];
        }
        if (!record) return std::vector<std::string>{"page build metadata is missing"};
        if ((record->flags & CompactCache::kComplex) != 0) return std::nullopt;
        entry.record = record;
    }
    std::vector<std::string> reasons;
    const bool current_minify = effective_page_minify(info, config);
    const bool generic_hash = (entry.flags() & CompactCache::kGenericHash) != 0;
    const std::uint64_t tracked_hash = compact_tracked_hash(config, info, content_rel, output_rel, current_minify, generic_hash);
    const std::uint64_t hooks_hash = compact_hooks_hash(build_script_signature(info), generic_hash);
    if (tracked_hash != entry.tracked_hash() || hooks_hash != entry.hooks_hash()) {
        reasons.push_back("page build metadata changed");
        return reasons;
    }
    const std::int64_t stamp_seconds = entry.mtime_seconds();
    const std::uint32_t stamp_nanoseconds = entry.mtime_nanoseconds();
    auto newer = [&](const filesystem::DependencyStatus& status) {
        return status.mtime.seconds > stamp_seconds ||
               (status.mtime.seconds == stamp_seconds && status.mtime.nanoseconds >= stamp_nanoseconds);
    };
    cc.for_each_absent(entry, [&](std::string_view path) {
        if (observed_path_exists(path, cache, true)) reasons.push_back("path that was absent now exists: " + std::string(path));
    });
    bool fallback = false;
    cc.for_each_dep(entry, [&](std::string_view value) {
        if (fallback) return;
        if (value == ".nift/project.fingerprint" || value == ".nift/hierarchy.fingerprint") { fallback = true; return; }
        const auto status = cached_dependency_status(value, cache, true);
        if (!status.exists || status.error) reasons.push_back("dependency removed: " + std::string(value));
        else if (newer(status)) reasons.push_back("dependency changed: " + std::string(value));
    });
    if (fallback) {
        reasons.push_back("page build metadata changed");
        return reasons;
    }
    std::optional<fs::path> normalized_root_holder;
    auto normalized_root = [&]() -> const fs::path& {
        if (!normalized_root_holder) normalized_root_holder = root.lexically_normal();
        return *normalized_root_holder;
    };
    cc.for_each_req(entry, [&](std::string_view value) {
        const auto requirement_status = cached_dependency_status(value, cache, true);
        if (!requirement_status.exists || requirement_status.error) {
            const fs::path requirement = (root / std::string(value)).lexically_normal();
            if (!metadata_path_is_safe(requirement, normalized_root())) {
                reasons.push_back("page build metadata has an invalid requirement");
                return;
            }
            if (!is_tracked_output(requirement)) {
                reasons.push_back("required path missing: " + std::string(value));
                return;
            }
        }
        if (!fs_root_boundary_.empty()) {
            const fs::path requirement = (root / std::string(value)).lexically_normal();
            if (!filesystem::path_within(fs::path(fs_root_boundary_), requirement))
                reasons.push_back("required path escapes configured filesystem root: " + std::string(value));
        }
    });
    bool skip_user_dependencies = false;
    if (dir_snapshot_loaded_)
        skip_user_dependencies = content_parent_skip_user_dependencies(relative_parent_view(content_rel), cache);
    if (!skip_user_dependencies) {
        std::set<std::string> user_dependencies;
        if (!load_user_dependencies(info, user_dependencies, nullptr)) {
            reasons.push_back("user dependency metadata is invalid");
        } else {
            fs::path sidecar_rel(content_rel);
            sidecar_rel.replace_extension(".deps.json");
            if (!content_rel.empty() && user_dependencies.count(sidecar_rel.generic_string()) != 0) {
                // A compact/eligible record only exists for a page whose sidecar
                // was absent when built. If it appeared later it is new user
                // metadata even when every declared dependency is older than the
                // page metadata stamp.
                reasons.push_back("user dependency metadata changed");
            }
            for (const auto& dependency_name : user_dependencies) {
                const std::string reason = "dependency changed: " + dependency_name;
                const std::string removed = "dependency removed: " + dependency_name;
                if (std::find(reasons.begin(), reasons.end(), reason) != reasons.end() ||
                    std::find(reasons.begin(), reasons.end(), removed) != reasons.end()) continue;
                const auto status = cached_dependency_status(dependency_name, cache);
                if (!status.exists || status.error) reasons.push_back(removed);
                else if (newer(status)) reasons.push_back(reason);
            }
        }
    }
    return reasons;
}

bool ProjectInfo::observed_path_exists(std::string_view path, DependencyStatusCache* cache, bool stable_key) const {
    (void)cache;
    (void)stable_key;
#ifndef _WIN32
    if (cache) {
        if (const auto* alias = cache->pointer_alias(path, stable_key)) return alias->exists;
    }
    if (stable_key || simple_relative_path_view(path, true)) {
        return cached_dependency_status(path, cache, stable_key).exists;
    }
#endif
    std::error_code error;
    const auto status = fs::status(nift::observe::resolve(root, std::string(path)), error);
    return !error && status.type() != fs::file_type::not_found;
}

std::vector<std::string> ProjectInfo::build_reasons(const TrackedInfo& info, DependencyStatusCache* cache, bool record_hybrid_refresh) const {
#ifndef _WIN32
    if (config.incremental_mode == "modified" && !identity_catalogue_) {
        std::string& fast_content_rel = nift::tls::owned<FastContentRelativeBuf>().value;
        std::string& fast_output_rel = nift::tls::owned<FastOutputRelativeBuf>().value;
        if (!content_relative_fast_into(info, fast_content_rel)) fast_content_rel.clear();
        if (!output_relative_fast_into(info, fast_output_rel)) fast_output_rel.clear();
        std::string fast_page_info;
        std::string fast_output;
#ifndef _WIN32
        const bool fast_paths_ready = !fast_content_rel.empty() && !fast_output_rel.empty();
#else
        fast_page_info = info_path_fast(info);
        fast_output = output_path_fast(info);
        const bool fast_paths_ready = !fast_output.empty() && !fast_page_info.empty() && !fast_content_rel.empty() && !fast_output_rel.empty();
#endif
        if (fast_paths_ready) {
            std::vector<std::string> reasons;
            if (!failed_pages_.empty() && failed_pages_.count(info.name)) reasons.push_back("previous build of this page failed");
            if (!pending_pages_.empty() && pending_pages_.count(info.name)) reasons.push_back("previous build was interrupted before this page completed");
            {
              const std::string_view output_parent_view = relative_parent_view(fast_output_rel);
              bool output_checked = false;
              if (dir_snapshot_loaded_)
                  output_checked = output_parent_checked(output_parent_view, cache);
              if (!output_checked) {
                  // When a snapshot lookup missed/mismatched, list the output
                  // parent once per build and check the basename from the
                  // directory entries. This is dramatically cheaper than one
                  // stat per page in a flat 267k-file directory and still
                  // detects externally deleted outputs.
#ifndef _WIN32
                  const std::string output_parent(output_parent_view);
                  const std::string_view fast_output_view(fast_output_rel);
                  const std::size_t output_slash = fast_output_view.find_last_of('/');
                  const std::string_view output_name_view = fast_output_view.substr(output_slash == std::string_view::npos ? 0 : output_slash + 1);
                  bool exists = false;
                  {
                      std::lock_guard<std::mutex> lock(output_listing_mutex_);
                      auto found = output_dir_listings_.find(output_parent);
                      if (found == output_dir_listings_.end()) {
                          auto listing = std::make_shared<std::unordered_set<std::string>>();
                          std::string dir = root.native();
                          if (!output_parent.empty() && output_parent != ".") {
                              if (!dir.empty() && dir.back() != '/') dir.push_back('/');
                              dir += output_parent;
                          }
                          if (DIR* handle = ::opendir(dir.c_str())) {
                              while (const auto* entry = ::readdir(handle)) {
                                  if (entry->d_name[0] == '.' && (entry->d_name[1] == 0 || (entry->d_name[1] == '.' && entry->d_name[2] == 0))) continue;
                                  listing->emplace(entry->d_name);
                              }
                              ::closedir(handle);
                          }
                          found = output_dir_listings_.emplace(output_parent, std::move(listing)).first;
                      }
                      exists = found->second->find(std::string(output_name_view)) != found->second->end();
                  }
                  if (!exists) reasons.push_back("generated output is missing");
#else
                  if (!filesystem::path_exists_native(fast_output.c_str())) reasons.push_back("generated output is missing");
#endif
              }
            }
            if (authoritative_metadata_) {
                if (auto authoritative_reasons = authoritative_page_reasons(info, fast_content_rel, fast_output_rel, cache)) {
                    reasons.insert(reasons.end(), authoritative_reasons->begin(), authoritative_reasons->end());
                    return reasons;
                }
                // Complex/non-consolidated page: read its authoritative .info file below.
            }
            filesystem::DependencyStatus page_info_status;
            if (fast_page_info.empty()) fast_page_info = info_path_fast(info);
            page_info_status = filesystem::dependency_status_native(fast_page_info.c_str());
            if (!page_info_status.exists) {
                reasons.push_back("page build metadata is missing");
                return reasons;
            }
            if (!page_info_status.error) {
                if (!config.strict_values && compact_cache_) {
                    const CompactCache& cache_ref = *compact_cache_;
                    CompactCache::Entry entry;
                    bool found = false;
                    bool overridden = false;
                    const auto appended = cache_ref.append_entries.find(info.name);
                    if (appended != cache_ref.append_entries.end()) {
                        overridden = true;
                        if ((appended->second.flags & CompactCache::kComplex) == 0) {
                            entry.raw = &appended->second;
                            found = true;
                        }
                    }
                    if (!overridden) {
                        const CompactCache::Record* record = nullptr;
                        if (cache_ref.aligned) {
                            if (info.order < cache_ref.header.tracked_count) record = &cache_ref.records[info.order];
                        } else {
                            std::uint32_t record_index = 0;
                            if (cache_ref.find_record_by_name(info.name, record_index)) record = &cache_ref.records[record_index];
                        }
                        if (record && (record->flags & CompactCache::kComplex) == 0) {
                            entry.record = record;
                            found = true;
                        }
                    }
                    if (found &&
                        entry.mtime_seconds() == page_info_status.mtime.seconds &&
                        entry.mtime_nanoseconds() == page_info_status.mtime.nanoseconds) {
                        const bool current_minify = effective_page_minify(info, config);
                        const bool generic_hash = (entry.flags() & CompactCache::kGenericHash) != 0;
                        const std::uint64_t tracked_hash = compact_tracked_hash(config, info, fast_content_rel, fast_output_rel, current_minify, generic_hash);
                        const std::uint64_t hooks_hash = compact_hooks_hash(build_script_signature(info), generic_hash);
                        if (tracked_hash == entry.tracked_hash() && hooks_hash == entry.hooks_hash()) {
                            std::vector<std::string> compact_reasons;
                            bool fallback = false;
                            cache_ref.for_each_absent(entry, [&](std::string_view path) {
                                if (observed_path_exists(path, cache, true)) compact_reasons.push_back("path that was absent now exists: " + std::string(path));
                            });
                            cache_ref.for_each_dep(entry, [&](std::string_view value) {
                                if (fallback) return;
                                if (value == ".nift/project.fingerprint" || value == ".nift/hierarchy.fingerprint") { fallback = true; return; }
                                const auto status = cached_dependency_status(value, cache, true);
                                if (!status.exists || status.error) compact_reasons.push_back("dependency removed: " + std::string(value));
                                else if (status.mtime >= page_info_status.mtime) compact_reasons.push_back("dependency changed: " + std::string(value));
                            });
                            if (!fallback) {
                                const fs::path normalized_root = root.lexically_normal();
                                cache_ref.for_each_req(entry, [&](std::string_view value) {
                                    const auto requirement_status = cached_dependency_status(value, cache, true);
                                    if (!requirement_status.exists || requirement_status.error) {
                                        const fs::path requirement = (root / std::string(value)).lexically_normal();
                                        if (!metadata_path_is_safe(requirement, normalized_root)) {
                                            compact_reasons.push_back("page build metadata has an invalid requirement");
                                            return;
                                        }
                                        if (!is_tracked_output(requirement)) {
                                            compact_reasons.push_back("required path missing: " + std::string(value));
                                            return;
                                        }
                                    }
                                    if (!fs_root_boundary_.empty()) {
                                        const fs::path requirement = (root / std::string(value)).lexically_normal();
                                        if (!filesystem::path_within(fs::path(fs_root_boundary_), requirement))
                                            compact_reasons.push_back("required path escapes configured filesystem root: " + std::string(value));
                                    }
                                });
                                bool skip_user_dependencies = false;
                                if (dir_snapshot_loaded_)
                                    skip_user_dependencies = content_parent_skip_user_dependencies(relative_parent_view(fast_content_rel), cache);
                                if (!skip_user_dependencies) {
                                    std::set<std::string> user_dependencies;
                                    if (!load_user_dependencies(info, user_dependencies, nullptr)) {
                                        compact_reasons.push_back("user dependency metadata is invalid");
                                    } else {
                                        for (const auto& dependency_name : user_dependencies) {
                                            const std::string reason = "dependency changed: " + dependency_name;
                                            const std::string removed = "dependency removed: " + dependency_name;
                                            if (std::find(compact_reasons.begin(), compact_reasons.end(), reason) != compact_reasons.end() ||
                                                std::find(compact_reasons.begin(), compact_reasons.end(), removed) != compact_reasons.end()) continue;
                                            const auto status = cached_dependency_status(dependency_name, cache);
                                            if (!status.exists || status.error) compact_reasons.push_back(removed);
                                            else if (status.mtime >= page_info_status.mtime) compact_reasons.push_back(reason);
                                        }
                                    }
                                }
                            }
                            if (!fallback) {
                                reasons.insert(reasons.end(), compact_reasons.begin(), compact_reasons.end());
                                return reasons;
                            }
                        }
                    }
                }
                std::optional<std::string> bytes;
                bool parsed_ok = false;
                auto& data = nift::tls::owned<FastPageInfo>();
                {
                  bytes = filesystem::read_file_checked_native(fast_page_info.c_str());
                  if (bytes) parsed_ok = parse_page_info_fast(std::string_view(*bytes), data);
                }
                if (parsed_ok) {
                    if (config.strict_values) {
                        const bool valid = data.has_unknown_values &&
                            std::isfinite(data.unknown_values) && data.unknown_values >= 0 &&
                            std::floor(data.unknown_values) == data.unknown_values;
                        if (!valid) reasons.push_back("strict-values is on and the page's build metadata has no unknown-value record (needs verification)");
                        else if (data.unknown_values > 0) reasons.push_back("strict-values is on and the page published unknown $[...] values");
                    }
                    if (!data.site_warnings.empty()) {
                        std::vector<std::string> recorded;
                        recorded.reserve(data.site_warnings.size());
                        for (auto w : data.site_warnings) recorded.emplace_back(w);
                        std::lock_guard<std::mutex> lock(outstanding_warning_mutex_);
                        outstanding_warnings_[info.name] = std::move(recorded);
                    }
                    { for (const auto& path : data.absent) {
                        if (observed_path_exists(path, cache))
                            reasons.push_back("path that was absent now exists: " + std::string(path));
                    } }
                    if (data.platform.has_value() && *data.platform != target_)
                        reasons.push_back("platform changed");
                    if (data.environment_snapshot.has_value() &&
                        *data.environment_snapshot != nift::observe::environment_fingerprint())
                        reasons.push_back("environment changed");
                    const std::string_view current_engine = nift::flags::resolved_template_engine(config.template_engine);
                    const std::string_view recorded_engine = data.template_engine.empty() ? std::string_view("legacy") : data.template_engine;
                    if (recorded_engine != current_engine) reasons.push_back("template engine changed");

                    if (data.old_hooks != build_script_signature(info)) reasons.push_back("build scripts changed");
                    if (data.name != info.name) reasons.push_back("tracked name changed");
                    if (data.title != info.title) reasons.push_back("tracked title changed");
                    if (data.template_path != info.template_path) reasons.push_back("tracked template changed");
                    if (data.content_rel != fast_content_rel) reasons.push_back("tracked content path changed");
                    if (data.output_rel != fast_output_rel) reasons.push_back("tracked output path changed");

                    const bool current_paginate = info.paginate_value().has_value();
                    if (data.pagination != current_paginate) reasons.push_back("pagination setting changed");
                    const bool stored_pages_valid = std::isfinite(data.pagination_pages) &&
                        std::floor(data.pagination_pages) == data.pagination_pages && data.pagination_pages >= 0;
                    const std::size_t stored_pages = stored_pages_valid ? static_cast<std::size_t>(data.pagination_pages) : 0;
                    if (!stored_pages_valid) reasons.push_back("page build metadata has invalid pagination page count");
                    if (current_paginate) {
                        const fs::path current_content = content_path(info);
                        const fs::path effective_template = info.paginate_value()->template_path.has_value()
                            ? (root / *info.paginate_value()->template_path).lexically_normal()
                            : current_content.parent_path() / (current_content.stem().generic_string() + ".paginate.html");
                        std::string effective_separator;
                        if (info.paginate_value()->separator_path.has_value())
                            effective_separator = relative((root / *info.paginate_value()->separator_path).lexically_normal());
                        else {
                            const fs::path candidate = current_content.parent_path() / (current_content.stem().generic_string() + ".separator.html");
                            if (filesystem::path_exists(candidate)) effective_separator = relative(candidate);
                        }
                        if (!std::isfinite(data.pagination_items) ||
                            std::floor(data.pagination_items) != data.pagination_items ||
                            data.pagination_items != static_cast<double>(info.paginate_value()->items_per_page))
                            reasons.push_back("pagination items-per-page changed");
                        if (data.pagination_template != relative(effective_template)) reasons.push_back("pagination template changed");
                        if (data.pagination_separator != effective_separator) reasons.push_back("pagination separator changed");
                        for (std::size_t page = 2; page <= stored_pages; ++page)
                            if (!filesystem::path_exists(pagination_output_path(info, page)))
                                reasons.push_back("generated pagination output is missing: " + relative(pagination_output_path(info, page)));
                    } else if (data.pagination_items != 0 || !data.pagination_template.empty() ||
                               !data.pagination_separator.empty() || stored_pages != 0) {
                        reasons.push_back("pagination setting changed");
                    }

                    const bool current_minify = effective_page_minify(info, config);
                    if (data.minify != current_minify) reasons.push_back("minification setting changed");
                    const int expected_minify_version = current_minify ? minify::format_version : 0;
                    if (!std::isfinite(data.minify_version) ||
                        std::floor(data.minify_version) != data.minify_version ||
                        data.minify_version != expected_minify_version)
                        reasons.push_back("minifier version changed");

                    bool saved_edges_clean = true;
                    { for (const auto& value : data.dependencies) {
                        if (value == ".nift/project.fingerprint") {
                            saved_edges_clean = false;
                            refresh_project_fingerprint();
                            const std::string current = filesystem::read_file_checked(root / ".nift/project.fingerprint").value_or(std::string{});
                            if (current != data.project_fingerprint) reasons.push_back("project model changed");
                            continue;
                        }
                        if (value == ".nift/hierarchy.fingerprint") {
                            saved_edges_clean = false;
                            const std::string current = refresh_hierarchy_fingerprint();
                            if (current != data.hierarchy_fingerprint) reasons.push_back("hierarchy structure changed");
                            continue;
                        }
                        const auto status = cached_dependency_status(value, cache);
                        if (!status.exists || status.error) {
                            saved_edges_clean = false;
                            reasons.push_back("dependency removed: " + std::string(value));
                        } else if (status.mtime >= page_info_status.mtime) {
                            saved_edges_clean = false;
                            reasons.push_back("dependency changed: " + std::string(value));
                        }
                    } }
                    const fs::path normalized_root = root.lexically_normal();
                    { for (const auto& value : data.reqs) {
                        const auto requirement_status = cached_dependency_status(value, cache);
                        if (!requirement_status.exists || requirement_status.error) {
                            const fs::path requirement = (root / std::string(value)).lexically_normal();
                            if (!metadata_path_is_safe(requirement, normalized_root)) {
                                reasons.push_back("page build metadata has an invalid requirement");
                                continue;
                            }
                            if (!is_tracked_output(requirement)) {
                                reasons.push_back("required path missing: " + std::string(value));
                                continue;
                            }
                        }
                        if (!fs_root_boundary_.empty()) {
                            const fs::path requirement = (root / std::string(value)).lexically_normal();
                            if (!filesystem::path_within(fs::path(fs_root_boundary_), requirement))
                                reasons.push_back("required path escapes configured filesystem root: " + std::string(value));
                        }
                    } }
                    bool skip_user_dependencies = false;
                    if (data.sidecar_known_absent && dir_snapshot_loaded_) {
                        const std::string content_parent = relative_parent_of(fast_content_rel);
                        const auto found = dir_snapshot_.find(content_parent);
                        if (found != dir_snapshot_.end()) {
                            const auto status = cached_dependency_status(content_parent, cache);
                            if (dependency_mtime_matches(status, found->second.first, found->second.second)) skip_user_dependencies = true;
                            else record_dir_snapshot_mismatch(content_parent);
                        } else {
                            const auto status = cached_dependency_status(content_parent, cache);
                            const bool absent_parent = !status.exists && (!status.error ||
                                status.error.value() == ENOENT || status.error.value() == ENOTDIR);
                            if (absent_parent) skip_user_dependencies = true;
                            else record_dir_snapshot_mismatch(content_parent);
                        }
                    }
                    if (!skip_user_dependencies) {
                        std::set<std::string> user_dependencies;
                                                if (!load_user_dependencies(info, user_dependencies, nullptr)) {
                            reasons.push_back("user dependency metadata is invalid");
                        } else {
                            for (const auto& dependency_name : user_dependencies) {
                                const std::string reason = "dependency changed: " + dependency_name;
                                const std::string removed = "dependency removed: " + dependency_name;
                                if (std::find(reasons.begin(), reasons.end(), reason) != reasons.end() ||
                                    std::find(reasons.begin(), reasons.end(), removed) != reasons.end()) continue;
                                const auto status = cached_dependency_status(dependency_name, cache);
                                if (!status.exists || status.error) reasons.push_back(removed);
                                else if (status.mtime >= page_info_status.mtime) reasons.push_back(reason);
                            }
                        }
                    }
                    (void)saved_edges_clean;
                    return reasons;
                }
            }
        }
    }
#endif
    return build_reasons_json(info, cache, record_hybrid_refresh);
}

bool ProjectInfo::authoritative_fast_validate() {
#ifndef _WIN32
    if (!authoritative_fast_loaded_ || !compact_cache_ || !compact_cache_->authoritative) return false;
    if (!failed_pages_.empty() || !pending_pages_.empty() || failed_pages_dirty_ || !compact_delta_clean_) return false;
    const CompactCache& cc = *compact_cache_;
    if (cc.header.append_size != 0 || cc.header.tracked_count != total_tracked_count_) return false;
    const std::uint64_t empty_generic = compact_hooks_hash(std::string_view{}, true);
    const std::uint64_t empty_legacy = compact_hooks_hash(std::string_view{}, false);
    auto relative_from_name = [&](std::string_view name, const std::string& directory,
                                  const std::string& extension, std::string& out) -> bool {
        if (directory.empty() || extension.empty()) return false;
        out.clear();
        if (name == "/") { out = directory + "index" + extension; return true; }
        if (name.empty()) return false;
        if (name.back() == '/') { out.reserve(directory.size() + name.size() + 5 + extension.size());
            if (!simple_relative_path_view(name, true)) return false;
            out = directory; out.append(name); out += "index"; out += extension; return true; }
        if (!simple_relative_path_view(name)) return false;
        out.reserve(directory.size() + name.size() + extension.size());
        out = directory; out.append(name); out += extension;
        return true;
    };
    auto check_entry = [&](const CompactCache::Entry& entry, DependencyStatusCache* cache) -> bool {
        if ((entry.flags() & CompactCache::kComplex) != 0) return false;
        const bool generic = (entry.flags() & CompactCache::kGenericHash) != 0;
        if (entry.hooks_hash() != (generic ? empty_generic : empty_legacy)) return false;
        const std::string_view name = entry.record ? cc.string(entry.record->name_id)
            : std::string_view(entry.raw->name, entry.raw->name_length);
        std::string content_rel, output_rel;
        if (!relative_from_name(name, fast_content_dir_, config.content_ext, content_rel) ||
            !relative_from_name(name, fast_output_dir_, config.output_ext, output_rel)) return false;
        if (!output_parent_checked(relative_parent_view(output_rel), cache)) return false;
        if (!content_parent_skip_user_dependencies(relative_parent_view(content_rel), cache)) return false;
        bool ok = true;
        cc.for_each_absent(entry, [&](std::string_view path) {
            if (ok && observed_path_exists(path, cache, true)) ok = false;
        });
        if (!ok) return false;
        cc.for_each_dep(entry, [&](std::string_view value) {
            if (!ok) return;
            if (value == ".nift/project.fingerprint" || value == ".nift/hierarchy.fingerprint") { ok = false; return; }
            const auto status = cached_dependency_status(value, cache, true);
            if (!status.exists || status.error) { ok = false; return; }
            if (status.mtime.seconds > entry.mtime_seconds() ||
                (status.mtime.seconds == entry.mtime_seconds() &&
                 status.mtime.nanoseconds >= entry.mtime_nanoseconds())) ok = false;
        });
        if (!ok) return false;
        cc.for_each_req(entry, [&](std::string_view value) {
            if (!ok) return;
            const auto status = cached_dependency_status(value, cache, true);
            if (!status.exists || status.error) ok = false;
        });
        return ok;
    };
    DependencyStatusCache delta_cache;
    for (const auto& item : cc.append_entries) {
        CompactCache::Entry entry;
        entry.raw = &item.second;
        if (!check_entry(entry, &delta_cache)) return false;
    }
    const unsigned hardware = std::max(1u, std::thread::hardware_concurrency());
    std::size_t thread_count = config.build_threads < 0
        ? static_cast<std::size_t>(-static_cast<long long>(config.build_threads)) * hardware
        : (config.build_threads == 0 ? hardware : static_cast<std::size_t>(config.build_threads));
    thread_count = std::max<std::size_t>(1, std::min<std::size_t>(thread_count, cc.header.tracked_count));
    std::atomic<bool> bad{false};
    std::vector<std::thread> workers;
    workers.reserve(thread_count);
    for (std::size_t t = 0; t < thread_count; ++t) {
        const std::size_t begin = (cc.header.tracked_count * t) / thread_count;
        const std::size_t end = (cc.header.tracked_count * (t + 1)) / thread_count;
        workers.emplace_back([&, begin, end] {
            DependencyStatusCache cache;
            for (std::size_t index = begin; index < end; ++index) {
                if (bad.load(std::memory_order_relaxed)) break;
                const CompactCache::Record& rec = cc.records[index];
                if (!cc.append_entries.empty() && cc.append_entries.find(cc.string(rec.name_id)) != cc.append_entries.end()) continue;
                CompactCache::Entry entry;
                entry.record = &rec;
                if (!check_entry(entry, &cache)) { bad.store(true, std::memory_order_relaxed); break; }
                if ((index - begin + 1) % 4096 == 0) release_pack_record_range(index + 1 - 4096, 4096);
            }
        });
    }
    for (auto& worker : workers) worker.join();
    return !bad.load();
#else
    return false;
#endif
}

std::vector<std::string> ProjectInfo::build_reasons_json(const TrackedInfo& info, DependencyStatusCache* cache, bool record_hybrid_refresh) const {
    std::vector<std::string> reasons;
    bool hybrid_metadata_refresh = false;
    std::map<std::string, std::string> verified_hybrid_stamps;
    const bool hybrid_experimental = config.incremental_mode == "hybrid" || config.incremental_mode == "hybrid-exp";
    if (authoritative_metadata_) {
        std::string content_rel;
        std::string output_rel;
#ifndef _WIN32
        content_rel = content_relative_fast(info);
        output_rel = output_relative_fast(info);
#endif
        if (content_rel.empty()) content_rel = relative(content_path(info));
        if (output_rel.empty()) output_rel = relative(output_path(info));
        if (auto authoritative_reasons = authoritative_page_reasons(info, content_rel, output_rel, cache)) {
            if (!failed_pages_.empty() && failed_pages_.count(info.name)) reasons.push_back("previous build of this page failed");
            if (!pending_pages_.empty() && pending_pages_.count(info.name)) reasons.push_back("previous build was interrupted before this page completed");
            if (!filesystem::path_exists(output_path(info))) reasons.push_back("generated output is missing");
            reasons.insert(reasons.end(), authoritative_reasons->begin(), authoritative_reasons->end());
            return reasons;
        }
        // Complex/non-consolidated page: use its authoritative .info file.
    }
#ifndef _WIN32
    const std::string fast_output = output_path_fast(info);
    const std::string fast_page_info = info_path_fast(info);
    const std::string fast_content_rel = content_relative_fast(info);
    const std::string fast_output_rel = output_relative_fast(info);
#endif
    fs::path output;
    fs::path page_info;
    filesystem::DependencyStatus page_info_status;
    // D-020: a page whose last build failed keeps its last-good output and
    // page-info, and is rebuilt whatever else is (un)changed.
    if (failed_pages_.count(info.name)) reasons.push_back("previous build of this page failed");
    if (pending_pages_.count(info.name)) reasons.push_back("previous build was interrupted before this page completed");

#ifndef _WIN32
    if (!fast_output.empty() && !fast_page_info.empty()) {
        if (!filesystem::path_exists_native(fast_output.c_str())) reasons.push_back("generated output is missing");
        page_info_status = filesystem::dependency_status_native(fast_page_info.c_str());
        if (!page_info_status.exists) {
            reasons.push_back("page build metadata is missing");
            return reasons;
        }
    } else
#endif
    {
        output = output_path(info);
        page_info = info_path(info);
        if (!filesystem::path_exists(output)) reasons.push_back("generated output is missing");
        page_info_status = filesystem::dependency_status(page_info);
        if (!page_info_status.exists) {
            reasons.push_back("page build metadata is missing");
            return reasons;
        }
    }

    std::optional<std::string> fast_metadata_bytes;
#ifndef _WIN32
    if (hybrid_experimental && !config.strict_values && reasons.empty() &&
        !fast_page_info.empty() && !fast_content_rel.empty() && !fast_output_rel.empty() &&
        page_info_status.exists && !page_info_status.error) {
        bool overlay_free = false;
        {
            std::lock_guard<std::mutex> lock(hybrid_refresh_mutex_);
            ensure_hybrid_refresh_overlay_loaded_locked();
            overlay_free = hybrid_overlay_version_ == 0 && !hybrid_refresh_corrupt_;
        }
        const auto template_status = cached_dependency_status(info.template_path, cache);
        const bool template_clean = template_status.exists && !template_status.error &&
            !(template_status.mtime >= page_info_status.mtime);
        if (overlay_free && template_clean) {
            fast_metadata_bytes = filesystem::read_file_checked_native(fast_page_info.c_str());
            if (fast_metadata_bytes) {
                auto& data = nift::tls::owned<FastPageInfo>();
                if (parse_page_info_fast(std::string_view(*fast_metadata_bytes), data)) {
                    bool clean = data.site_warnings.empty() &&
                        data.name == info.name &&
                        data.title == info.title &&
                        data.template_path == info.template_path &&
                        data.content_rel == fast_content_rel &&
                        data.output_rel == fast_output_rel;
                    if (clean) {
                        const bool current_paginate = info.paginate_value().has_value();
                        if (current_paginate || data.pagination ||
                            data.pagination_items != 0 || !data.pagination_template.empty() ||
                            !data.pagination_separator.empty() || data.pagination_pages != 0)
                            clean = false;
                    }
                    if (clean) {
                        const bool current_minify = effective_page_minify(info, config);
                        const int expected_minify_version = current_minify ? minify::format_version : 0;
                        clean = data.minify == current_minify &&
                                std::isfinite(data.minify_version) &&
                                std::floor(data.minify_version) == data.minify_version &&
                                data.minify_version == expected_minify_version;
                    }
                    if (clean) {
                        const std::string current_hooks = build_script_signature(info);
                        const std::string_view recorded_engine = data.template_engine.empty()
                            ? std::string_view("legacy") : data.template_engine;
                        const std::string_view current_engine = nift::flags::resolved_template_engine(config.template_engine);
                        clean = data.old_hooks == current_hooks && recorded_engine == current_engine;
                    }
                    if (clean) {
                        if (data.platform.has_value() && *data.platform != target_) clean = false;
                        if (data.environment_snapshot.has_value() &&
                            *data.environment_snapshot != nift::observe::environment_fingerprint())
                            clean = false;
                    }
                    if (clean) {
                        for (const auto path : data.absent) {
                            if (observed_path_exists(path, cache)) { clean = false; break; }
                        }
                    }
                    if (clean && data.sidecar_known_absent &&
                        data.sidecar_platform_value == sidecar_platform()) {
                        std::string deps_path = content_path_fast(info);
                        const std::size_t slash = deps_path.find_last_of('/');
                        const std::size_t dot = deps_path.find_last_of('.');
                        if (dot != std::string::npos && (slash == std::string::npos || dot > slash))
                            deps_path.resize(dot);
                        deps_path += ".deps.json";
                        if (filesystem::path_exists_native(deps_path.c_str())) clean = false;
                    } else if (clean) {
                        clean = false;
                    }
                    const fs::path normalized_root = root.lexically_normal();
                    if (clean) {
                        for (const auto dep_view : data.dependencies) {
                            if (dep_view == ".nift/project.fingerprint" ||
                                dep_view == ".nift/hierarchy.fingerprint") { clean = false; break; }
                            const std::string dep_name(dep_view);
                            const fs::path dependency = (root / dep_name).lexically_normal();
                            if (!metadata_path_is_safe(dependency, normalized_root)) { clean = false; break; }
                            const auto status = cached_dependency_status(dep_view, cache);
                            if (!status.exists || status.error || !status.is_regular) { clean = false; break; }
                            const auto hash_it = std::find_if(data.dependency_hashes.begin(),
                                data.dependency_hashes.end(),
                                [&](const auto& entry) { return entry.first == dep_view; });
                            if (hash_it == data.dependency_hashes.end()) { clean = false; break; }
                            const std::string_view stored_hash = hash_it->second;
                            if (stored_hash.empty() || stored_hash.size() > 20 ||
                                stored_hash.find_first_not_of("0123456789") != std::string_view::npos) {
                                clean = false; break;
                            }
                            std::string_view stored_stamp;
                            bool found_stamp = false;
                            if (data.has_hybrid_stamps) {
                                std::size_t cursor = 0;
                                for (const auto dependency_view : data.dependencies) {
                                    const std::size_t sep = data.hybrid_stamps.find(';', cursor);
                                    const std::size_t end = sep == std::string_view::npos ? data.hybrid_stamps.size() : sep;
                                    if (dependency_view == dep_view) {
                                        stored_stamp = data.hybrid_stamps.substr(cursor, end - cursor);
                                        found_stamp = true;
                                        break;
                                    }
                                    if (sep == std::string_view::npos) break;
                                    cursor = sep + 1;
                                }
                            }
                            if (!found_stamp || stored_stamp.size() != 16) { clean = false; break; }
                            const HybridStampText current = encode_hybrid_stamp_text(status);
                            if (stored_stamp != std::string_view(current.data(), current.size())) { clean = false; break; }
                            if (status.mtime.seconds == page_info_status.mtime.seconds &&
                                status.mtime.nanoseconds == page_info_status.mtime.nanoseconds) {
                                clean = false; break;
                            }
                        }
                    }
                    if (clean) {
                        for (const auto req_view : data.reqs) {
                            const std::string req_name(req_view);
                            const fs::path requirement = (root / req_name).lexically_normal();
                            if (!metadata_path_is_safe(requirement, normalized_root)) { clean = false; break; }
                            const auto status = cached_dependency_status(req_view, cache);
                            if ((!status.exists || status.error) && !is_tracked_output(requirement)) { clean = false; break; }
                            if (!fs_root_boundary_.empty() &&
                                !filesystem::path_within(fs::path(fs_root_boundary_), requirement)) { clean = false; break; }
                        }
                    }
                    if (clean) return reasons;
                }
            }
        }
    }
#endif
    json::Document document;
    std::string error;
#ifndef _WIN32
    const bool metadata_loaded = fast_metadata_bytes
        ? nift_json::parse(*fast_metadata_bytes, document, error)
        : (!fast_page_info.empty()
            ? load_json_file_native(fast_page_info.c_str(), document, error)
            : load_json_file(page_info, document, error));
#else
    const bool metadata_loaded = load_json_file(page_info, document, error);
#endif
    if (!metadata_loaded || !document.is_object() ||
        !document.has("dependencies") || !document["dependencies"].is_array() ||
        !document.has("reqs") || !document["reqs"].is_array() ||
        !document.has("name") || !document["name"].is_string() ||
        !document.has("title") || !document["title"].is_string() ||
        !document.has("template") || !document["template"].is_string() ||
        !document.has("content") || !document["content"].is_string() ||
        !document.has("output") || !document["output"].is_string() ||
        !document.has("minify") || !document["minify"].is_bool() ||
        !document.has("minify-version") || !document["minify-version"].is_number() ||
        !document.has("pagination") || !document["pagination"].is_bool() ||
        !document.has("pagination-items-per-page") || !document["pagination-items-per-page"].is_number() ||
        !document.has("pagination-template") || !document["pagination-template"].is_string() ||
        !document.has("pagination-separator") || !document["pagination-separator"].is_string() ||
        !document.has("pagination-pages") || !document["pagination-pages"].is_number()) {
        reasons.push_back("page build metadata is invalid or from an older metadata format");
        return reasons;
    }
    const std::string_view current_engine = nift::flags::resolved_template_engine(config.template_engine);
    const std::string recorded_engine = !document.has("template-engine") ||
        (document["template-engine"].is_string() && document["template-engine"].string.empty())
        ? std::string("legacy")
        : (document["template-engine"].is_string() ? document["template-engine"].string : std::string("invalid"));
    if (recorded_engine != current_engine) reasons.push_back("template engine changed");
    if (config.incremental_mode == "hybrid" || config.incremental_mode == "hybrid-exp")
        apply_hybrid_refresh_overlay(info.name, page_info_status, document);
    const bool legacy_hybrid_stamps = (config.incremental_mode == "hybrid" || config.incremental_mode == "hybrid-exp") &&
        !document_has_compact_hybrid_stamps(document);

    // feature-site-dx (review R1): a page that published unknown $[...]
    // values literally is rebuilt when strict-values is on (so it fails);
    // pages without such values render identically either way. Recorded
    // warnings are collected for re-reporting by build summaries and status.
    if (config.strict_values) {
        // Round 2 (B1): a missing or invalid count means the page was never
        // verified (metadata from an older Nift, or edited): under strict it
        // is rebuilt, and fails if it has unknown values. Without strict a
        // missing field changes nothing.
        const bool valid = document.has("site-unknown-values") && document["site-unknown-values"].is_number() &&
            std::isfinite(document["site-unknown-values"].num) && document["site-unknown-values"].num >= 0 &&
            std::floor(document["site-unknown-values"].num) == document["site-unknown-values"].num;
        if (!valid) reasons.push_back("strict-values is on and the page's build metadata has no unknown-value record (needs verification)");
        else if (document["site-unknown-values"].num > 0) reasons.push_back("strict-values is on and the page published unknown $[...] values");
    }
    if (document.has("site-warnings") && document["site-warnings"].is_array()) {
        std::vector<std::string> recorded;
        for (const auto& item : document["site-warnings"].array) if (item.is_string()) recorded.push_back(item.string);
        if (!recorded.empty()) { std::lock_guard<std::mutex> lock(outstanding_warning_mutex_); outstanding_warnings_[info.name] = std::move(recorded); }
    }

    read_observation_reasons(document, reasons, cache);
    const std::string current_hooks = build_script_signature(info);
    const std::string old_hooks=document.has("build-hooks")&&document["build-hooks"].is_string()?document["build-hooks"].string:std::string{};
    if(old_hooks!=current_hooks) reasons.push_back("build scripts changed");
    if (document["name"].string != info.name) reasons.push_back("tracked name changed");
    if (document["title"].string != info.title) reasons.push_back("tracked title changed");
    if (document["template"].string != info.template_path) reasons.push_back("tracked template changed");
#ifndef _WIN32
    if (!fast_content_rel.empty() && !fast_output_rel.empty()) {
        if (document["content"].string != fast_content_rel) reasons.push_back("tracked content path changed");
        if (document["output"].string != fast_output_rel) reasons.push_back("tracked output path changed");
    } else
#endif
    {
        if (document["content"].string != relative(content_path(info))) reasons.push_back("tracked content path changed");
        if (document["output"].string != relative(output_path(info))) reasons.push_back("tracked output path changed");
    }

    const bool current_paginate = info.paginate_value().has_value();
    if (document["pagination"].boolean != current_paginate) reasons.push_back("pagination setting changed");
    const double stored_pages_value = document["pagination-pages"].num;
    const bool stored_pages_valid = std::isfinite(stored_pages_value) && std::floor(stored_pages_value) == stored_pages_value && stored_pages_value >= 0;
    const std::size_t stored_pages = stored_pages_valid ? static_cast<std::size_t>(stored_pages_value) : 0;
    if (!stored_pages_valid) reasons.push_back("page build metadata has invalid pagination page count");
    if (current_paginate) {
        const fs::path current_content = content_path(info);
        const fs::path effective_template = info.paginate_value()->template_path.has_value()
            ? (root / *info.paginate_value()->template_path).lexically_normal()
            : current_content.parent_path() / (current_content.stem().generic_string() + ".paginate.html");
        std::string effective_separator;
        if (info.paginate_value()->separator_path.has_value()) effective_separator = relative((root / *info.paginate_value()->separator_path).lexically_normal());
        else {
            const fs::path candidate = current_content.parent_path() / (current_content.stem().generic_string() + ".separator.html");
            if (filesystem::path_exists(candidate)) effective_separator = relative(candidate);
        }
        if (!std::isfinite(document["pagination-items-per-page"].num) ||
            std::floor(document["pagination-items-per-page"].num) != document["pagination-items-per-page"].num ||
            document["pagination-items-per-page"].num != static_cast<double>(info.paginate_value()->items_per_page))
            reasons.push_back("pagination items-per-page changed");
        if (document["pagination-template"].string != relative(effective_template)) reasons.push_back("pagination template changed");
        if (document["pagination-separator"].string != effective_separator) reasons.push_back("pagination separator changed");
        for (std::size_t page = 2; page <= stored_pages; ++page) {
            if (!filesystem::path_exists(pagination_output_path(info, page)))
                reasons.push_back("generated pagination output is missing: " + relative(pagination_output_path(info, page)));
        }
    } else if (document["pagination-items-per-page"].num != 0 ||
               !document["pagination-template"].string.empty() ||
               !document["pagination-separator"].string.empty() || stored_pages != 0) {
        reasons.push_back("pagination setting changed");
    }

    const bool current_minify = effective_page_minify(info, config);
    if (document["minify"].boolean != current_minify) reasons.push_back("minification setting changed");
    if (!page_info_status.exists || page_info_status.error) {
        reasons.push_back("page build metadata status is unavailable");
        return reasons;
    }
    const int expected_minify_version = current_minify ? minify::format_version : 0;
    if (!std::isfinite(document["minify-version"].num) ||
        std::floor(document["minify-version"].num) != document["minify-version"].num ||
        document["minify-version"].num != expected_minify_version)
        reasons.push_back("minifier version changed");

    bool saved_edges_clean=true;
    const fs::path normalized_root = root.lexically_normal();
    for (const auto& value : document["dependencies"].array) {
        if (!value.is_string()) {
            saved_edges_clean=false;
            reasons.push_back("page build metadata has an invalid dependency");
            continue;
        }

        if(config.incremental_mode=="modified" && identity_catalogue_ && value.string!=".nift/project.fingerprint" && value.string!=".nift/hierarchy.fingerprint") {
            auto id=identity_catalogue_->find(value.string);
            if(id!=niftid::invalid) {
                if(!metadata_path_is_safe_prepared(id)) {saved_edges_clean=false;reasons.push_back("page build metadata has an invalid dependency");continue;}
                const auto status=filesystem::dependency_status_native(identity_catalogue_->path(id));
                if(!status.exists || status.error) {saved_edges_clean=false;reasons.push_back("dependency removed: "+value.string);}
                else if(!page_info_status.exists || page_info_status.error || status.mtime>=page_info_status.mtime) {saved_edges_clean=false;reasons.push_back("dependency changed: "+value.string);}
                continue;
            }
        }
        // Modified mode only needs the dependency's mtime. Hash/hybrid modes
        // still need the normalized path for snapshot comparison.
        fs::path dependency;
        if (config.incremental_mode != "modified") {
            dependency = (root / value.string).lexically_normal();
            if (!metadata_path_is_safe(dependency, normalized_root)) {
                saved_edges_clean=false;
                reasons.push_back("page build metadata has an invalid dependency");
                continue;
            }
        }
        if (value.string == ".nift/project.fingerprint") {
            saved_edges_clean=false;
            // Value-based project dependency: the fingerprint file is rewritten
            // only when the shared project model changes, and the page records
            // the value it was built against, so staleness is decided by
            // comparing values instead of mtimes (which can collide between the
            // fingerprint write and the page-info write within one fast build).
            refresh_project_fingerprint();
            if (config.incremental_mode != "modified" && dependency_changed(dependency,filesystem::dependency_status(dependency),page_info_status,document,value.string,&hybrid_metadata_refresh,&verified_hybrid_stamps))
                reasons.push_back("dependency snapshot changed or invalid: " + value.string);
            const std::string current = filesystem::read_file_checked(root / ".nift/project.fingerprint").value_or(std::string{});
            std::string stored;
            if (document.has("project-fingerprint") && document["project-fingerprint"].is_string())
                stored = document["project-fingerprint"].string;
            if (current != stored)
                reasons.push_back("project model changed");
            continue;
        }
        if (value.string == ".nift/hierarchy.fingerprint") {
            saved_edges_clean=false;
            // Compact structural hierarchy dependency: one cached fingerprint
            // covering the page name/parentage structure, so add/remove/rename/
            // reparent invalidates hierarchy consumers without a per-page x
            // project-size dependency list. The fingerprint is computed once
            // and shared; do not recompute or re-read it per page.
            const std::string current = refresh_hierarchy_fingerprint();
            if (config.incremental_mode != "modified" && dependency_changed(dependency,filesystem::dependency_status(dependency),page_info_status,document,value.string,&hybrid_metadata_refresh,&verified_hybrid_stamps))
                reasons.push_back("dependency snapshot changed or invalid: " + value.string);
            std::string stored;
            if (document.has("hierarchy-fingerprint") && document["hierarchy-fingerprint"].is_string())
                stored = document["hierarchy-fingerprint"].string;
            if (current != stored)
                reasons.push_back("hierarchy structure changed");
            continue;
        }
        const auto status = cached_dependency_status(value.string, cache);
        if (!status.exists || status.error) {
            saved_edges_clean=false;reasons.push_back("dependency removed: " + value.string);
        } else if (dependency_changed(dependency, status, page_info_status, document, value.string, &hybrid_metadata_refresh, &verified_hybrid_stamps)) {
            saved_edges_clean=false;reasons.push_back("dependency changed: " + value.string);
        }
    }

    for (const auto& value : document["reqs"].array) {
        if (!value.is_string()) {
            reasons.push_back("page build metadata has an invalid requirement");
            continue;
        }
        const fs::path requirement = (root / value.string).lexically_normal();
        if (!metadata_path_is_safe(requirement, normalized_root)) {
            reasons.push_back("page build metadata has an invalid requirement");
            continue;
        }
        // A requirement produced by another currently tracked item is a checked
        // project relationship, not an existence check on that producer's
        // current artifact. The producer owns its own build state: if its output
        // is missing it will be selected independently, and if its build fails
        // the overall invocation fails without making otherwise-valid referrers
        // stale. Concrete/untracked requirements still rebuild the referrer when
        // their path disappears.
        const auto requirement_status = cached_dependency_status(value.string, cache);
        if ((!requirement_status.exists || requirement_status.error) && !is_tracked_output(requirement)) {
            reasons.push_back("required path missing: " + value.string);
            continue;
        }
        // CP03 B1: only an explicit filesystem-root policy revalidates cached
        // requirements. Unrestricted builds pay nothing for this check.
        if (!fs_root_boundary_.empty() &&
            !filesystem::path_within(fs::path(fs_root_boundary_), requirement)) {
            reasons.push_back("required path escapes configured filesystem root: " + value.string);
        }
    }

    auto apply_hybrid_refresh = [&]() {
        if (hybrid_experimental && hybrid_metadata_refresh && reasons.empty() && record_hybrid_refresh) {
            const fs::path info_file = page_info.empty() ? info_path(info) : page_info;
            if (legacy_hybrid_stamps) {
                // One-time legacy stamp upgrade keeps the historical page-info rewrite.
                if (!refresh_hybrid_metadata(info_file, &verified_hybrid_stamps))
                    reasons.push_back("could not refresh hybrid dependency metadata");
            } else {
                queue_hybrid_refresh(info.name, page_info_status, document, cache, &verified_hybrid_stamps);
            }
        }
    };
    // A user .deps.json file can itself be added or become invalid between builds.
    // Its dependencies are also present in page-info after a successful build, but
    // loading it here catches sidecar metadata changes before parsing starts.
    if(saved_edges_clean&&cached_user_dependencies_match(info,document)){apply_hybrid_refresh();return reasons;}
    std::set<std::string> user_dependencies;
    if (!load_user_dependencies(info, user_dependencies, nullptr)) {
        reasons.push_back("user dependency metadata is invalid");
    } else {
        for (const auto& dependency_name : user_dependencies) {
            const std::string reason = "dependency changed: " + dependency_name;
            const std::string removed = "dependency removed: " + dependency_name;
            if (std::find(reasons.begin(), reasons.end(), reason) != reasons.end() ||
                std::find(reasons.begin(), reasons.end(), removed) != reasons.end()) continue;

            const fs::path dependency = root / dependency_name;
            const auto status = filesystem::dependency_status(dependency);
            if (!status.exists || status.error)
                reasons.push_back(removed);
            else if (dependency_changed(dependency, status, page_info_status, document, dependency_name, &hybrid_metadata_refresh, &verified_hybrid_stamps))
                reasons.push_back(reason);
        }
    }

    apply_hybrid_refresh();
    return reasons;
}

bool ProjectInfo::needs_build(const TrackedInfo& info, std::string* reason) const {
    const auto reasons = build_reasons(info);
    if (reasons.empty()) return false;
    if (reason) *reason = reasons.front();
    return true;
}

void ProjectInfo::print_build_error(const BuildError& error) const {
    std::lock_guard<std::mutex> lock(console::output_mutex);
    std::cerr << console::error_label() << " while building " << console::path(error.tracked_name, true) << '\n';
    if (!error.source_file.empty()) {
        std::cerr << "  " << console::path(relative(error.source_file), true);
        if (error.line) {
            std::cerr << ':' << error.line;
            if (error.column) std::cerr << ':' << error.column;
        }
        std::cerr << '\n';
    }
    std::cerr << "  " << console::highlight_diagnostic_message(error.message) << '\n';
    if (!error.source_line.empty()) {
        const console::SourceExcerpt excerpt = console::render_source_excerpt(
            error.source_line, error.column, error.source_length);
        std::cerr << "    " << console::highlight_nift_source(
            excerpt.excerpt, excerpt.span_byte_start, excerpt.span_byte_length) << '\n';
        if (error.column) {
            const std::string marker =
                "^" + std::string(excerpt.underline_columns > 1 ? excerpt.underline_columns - 1 : 0, '~');
            std::cerr << "    " << std::string(excerpt.caret_columns, ' ')
                      << console::diagnostic_offender(marker) << '\n';
        }
    }
}

// feature-site-dx: one grep-friendly line per warning
//   warning: <file>:<line>:<col>: <message> [<kind>]
// followed by the source excerpt and caret, like build errors.
void ProjectInfo::print_outstanding_warning_summary(const std::set<std::string>& rebuilt) const {
    std::size_t outstanding = 0; std::vector<std::string> pages;
    for (const auto& [page, lines] : outstanding_warnings()) {
        if (rebuilt.count(page)) continue;
        outstanding += lines.size(); pages.push_back(page);
    }
    if (!outstanding) return;
    std::lock_guard<std::mutex> lock(console::output_mutex);
    std::cerr << console::warning_label() << ' ' << outstanding << " earlier warning" << (outstanding == 1 ? "" : "s")
              << " in " << pages.size() << " unchanged page" << (pages.size() == 1 ? "" : "s") << ": ";
    for (std::size_t p = 0; p < pages.size() && p < 5; ++p) std::cerr << (p ? ", " : "") << pages[p];
    if (pages.size() > 5) std::cerr << " (+" << pages.size() - 5 << " more)";
    std::cerr << " (nift status lists them)\n";
}

std::map<std::string, std::vector<std::string>> ProjectInfo::outstanding_warnings() const {
    std::map<std::string, std::vector<std::string>> result;
    std::lock_guard<std::mutex> lock(outstanding_warning_mutex_);
    for (const auto& [page, lines] : outstanding_warnings_) {
        for (const auto& line : lines) {
            const auto open = line.rfind(" [");
            const std::string kind = open == std::string::npos || line.back() != ']' ? std::string() : line.substr(open + 2, line.size() - open - 3);
            if (config.no_warn.count("all") || (!kind.empty() && config.no_warn.count(kind))) continue;
            result[page].push_back(line);
        }
    }
    return result;
}

void ProjectInfo::print_build_warning(const BuildWarning& warning) const {
    std::lock_guard<std::mutex> lock(console::output_mutex);
    std::cerr << console::warning_label() << ' ';
    if (!warning.source_file.empty()) {
        std::cerr << console::path(relative(warning.source_file), true);
        if (warning.line) std::cerr << ':' << warning.line << ':' << warning.column;
        std::cerr << ": ";
    }
    std::cerr << warning.message << " [" << warning.kind << "]\n";
    if (!warning.source_line.empty() && warning.column) {
        const console::SourceExcerpt excerpt = console::render_source_excerpt(
            warning.source_line, warning.column, warning.source_length);
        std::cerr << "    " << excerpt.excerpt << '\n';
        const std::string marker =
            "^" + std::string(excerpt.underline_columns > 1 ? excerpt.underline_columns - 1 : 0, '~');
        std::cerr << "    " << std::string(excerpt.caret_columns, ' ') << marker << '\n';
    }
}

void ProjectInfo::report_build_error(const BuildError& error, std::optional<BuildError>* out_error) const {
    if (out_error) {
        *out_error = error;
        return;
    }
    print_build_error(error);
}

// Runtime 2.0 CP02: dynamic reads observed while rendering. Each section is
// optional; metadata written by older versions simply has none of them.
void ProjectInfo::append_read_observations(std::string& output, const ReadObservations& observed) const {
    auto string_list = [&](const char* name, const std::set<std::string>& values) {
        if (values.empty()) return;
        output += ",\n  \"";
        output += name;
        output += "\": [";
        std::size_t i = 0;
        for (const auto& value : values) {
            output += i++ ? ", \"" : "\"";
            json::Document::append_escaped_string(output, value);
            output += "\"";
        }
        output += "]";
    };
    string_list("absent", observed.absent);
    if (!observed.kinds.empty()) {
        output += ",\n  \"kinds\": {";
        std::size_t i = 0;
        for (const auto& [path, kind] : observed.kinds) {
            output += i++ ? ", \"" : "\"";
            json::Document::append_escaped_string(output, path);
            output += "\": \"";
            json::Document::append_escaped_string(output, kind);
            output += "\"";
        }
        output += "}";
    }
    if (!observed.unreadable.empty()) {
        output += ",\n  \"unreadable\": {";
        std::size_t i = 0;
        for (const auto& [path, token] : observed.unreadable) {
            output += i++ ? ", \"" : "\"";
            json::Document::append_escaped_string(output, path);
            output += "\": \"";
            json::Document::append_escaped_string(output, token);
            output += "\"";
        }
        output += "}";
    }
    if (!observed.listings.empty()) {
        output += ",\n  \"listings\": {";
        std::size_t i = 0;
        for (const auto& [key, fingerprint] : observed.listings) {
            output += i++ ? ", \"" : "\"";
            json::Document::append_escaped_string(output, key);
            output += "\": \"" + fingerprint + "\"";
        }
        output += "}";
    }
    if (!observed.env.empty()) {
        output += ",\n  \"environment\": {";
        std::size_t i = 0;
        for (const auto& [name, value] : observed.env) {
            output += i++ ? ", \"" : "\"";
            json::Document::append_escaped_string(output, name);
            output += "\": ";
            if (value) {
                output += "\"";
                json::Document::append_escaped_string(output, *value);
                output += "\"";
            } else {
                output += "null";
            }
        }
        output += "}";
    }
    if (observed.platform) {
        output += ",\n  \"platform\": \"";
        json::Document::append_escaped_string(output, *observed.platform);
        output += "\"";
    }
    if (observed.environment_snapshot)
        output += ",\n  \"environment-snapshot\": \"" + nift::observe::environment_fingerprint() + "\"";
}

void ProjectInfo::read_observation_reasons(const json::Document& document, std::vector<std::string>& reasons, DependencyStatusCache* cache) const {
    if (document.has("absent") && document["absent"].is_array()) {
        for (const auto& value : document["absent"].array) {
            if (!value.is_string()) { reasons.push_back("page build metadata has an invalid absent path"); continue; }
            // Absent paths are commonly shared template-probe paths repeated by
            // every page; use the build-scoped stat cache instead of checking
            // the same path once per page.
            if (observed_path_exists(value.string, cache))
                reasons.push_back("path that was absent now exists: " + value.string);
        }
    }
    if (document.has("kinds") && document["kinds"].is_object()) {
        for (const auto& [path, kind] : document["kinds"].object) {
            const fs::path resolved = nift::observe::resolve(root, path);
            std::error_code error;
            // Same classification as Parser::inspect_path (symlinks followed).
            const auto status = fs::status(resolved, error);
            const std::string current = error || !fs::exists(status) ? std::string{} :
                fs::is_regular_file(status) ? "file" : fs::is_directory(status) ? "directory" : "other";
            if (!current.empty() && (!kind.is_string() || kind.string != current))
                reasons.push_back("path changed type: " + path);
        }
    }
    // feature-host-deps: a read that could not open an existing path (e.g.
    // permissions) is stale once the path opens differently (or at all).
    if (document.has("unreadable") && document["unreadable"].is_object()) {
        for (const auto& [path, token] : document["unreadable"].object) {
            const std::string current = filesystem::read_access_error(nift::observe::resolve(root, path));
            if (!token.is_string() || token.string != current) reasons.push_back("path readability changed: " + path);
        }
    }
    if (document.has("listings") && document["listings"].is_object()) {
        for (const auto& [key, fingerprint] : document["listings"].object) {
            if (!fingerprint.is_string() || listing_fingerprint_cached(key) != fingerprint.string)
                reasons.push_back("directory listing changed: " + key.substr(key.find(':') + 1));
        }
    }
    if (document.has("environment") && document["environment"].is_object()) {
        for (const auto& [name, recorded] : document["environment"].object) {
            const auto current = nift::observe::environment_value(name);
            const bool same = recorded.is_null() ? !current : (recorded.is_string() && current && *current == recorded.string);
            if (!same) reasons.push_back("environment variable changed: " + name);
        }
    }
    // `platform()` output depends on --platform (review of v45_target_smoke:
    // switching targets served the previous target's output in v4.12.0).
    if (document.has("platform") && (!document["platform"].is_string() || document["platform"].string != target_))
        reasons.push_back("platform changed");
    if (document.has("environment-snapshot") && document["environment-snapshot"].is_string() &&
        document["environment-snapshot"].string != nift::observe::environment_fingerprint())
        reasons.push_back("environment changed");
}

void ProjectInfo::remove_obsolete_info_files() {
    if (!authoritative_metadata_) return;
    // Collect the existing per-page metadata files from the metadata output
    // tree instead of probing every tracked path or faulting the whole mapped
    // page-cache on a large authoritative project. Most pages have no
    // .info.json; on 17.5M pages the old unconditional record walk added the
    // full page-cache size to RSS and 17.5M useless unlink calls.
    std::unordered_set<fs::path> info_files;
    bool scanned = false;
    bool overflow = false;
    const fs::path configured_output(config.output_dir);
    if (!configured_output.is_absolute()) {
        fs::path relative_output = configured_output.lexically_normal();
        const fs::path meta_root = (root / ".nift" / relative_output).lexically_normal();
        if (!relative_output.empty() && relative_output != "." && filesystem::path_within(root, meta_root)) {
            std::error_code ec;
            if (fs::is_directory(meta_root, ec) && !ec) {
                for (fs::recursive_directory_iterator it(meta_root, fs::directory_options::skip_permission_denied, ec), last;
                     !ec && it != last; it.increment(ec)) {
                    std::error_code entry_ec;
                    if (!it->is_regular_file(entry_ec) || entry_ec) continue;
                    const fs::path path = it->path().lexically_normal();
                    const std::string filename = path.filename().generic_string();
                    constexpr const char* suffix = ".info.json";
                    if (filename.size() > std::char_traits<char>::length(suffix) &&
                        filename.compare(filename.size() - std::char_traits<char>::length(suffix),
                                         std::char_traits<char>::length(suffix), suffix) == 0) {
                        if (info_files.size() >= 65536) { overflow = true; break; }
                        info_files.insert(path);
                    }
                }
                if (!ec) scanned = true;
            } else if (!ec) {
                scanned = true; // metadata output directory does not exist: no info files
            }
            if (ec) {
                info_files.clear();
                scanned = false;
            }
        }
    }
    auto page_info_path = [&](const TrackedInfo& info) -> fs::path { return info_path(info).lexically_normal(); };
    if (overflow) { info_files.clear(); scanned = false; }
    auto present = [&](const TrackedInfo& info) -> bool {
        if (scanned) return info_files.count(page_info_path(info)) != 0;
        return filesystem::path_exists(page_info_path(info));
    };
    bool any_info = false;
    for (const auto& info : tracked) {
        if (present(info)) { any_info = true; break; }
    }
    if (!any_info) return;
    ensure_info_pack_loaded();
    if (!compact_cache_ || !compact_cache_->authoritative) return;
    const CompactCache& cache = *compact_cache_;
    for (const auto& info : tracked) {
        if (!present(info)) continue;
        bool found = false;
        bool complex = false;
        const auto appended = cache.append_entries.find(info.name);
        if (appended != cache.append_entries.end()) {
            found = true;
            complex = (appended->second.flags & CompactCache::kComplex) != 0;
        } else {
            const CompactCache::Record* record = nullptr;
            if (cache.aligned) {
                if (info.order < cache.header.tracked_count) {
                    const auto* candidate = &cache.records[info.order];
                    if (cache.string(candidate->name_id) == info.name) record = candidate;
                }
            } else {
                std::uint32_t record_index = 0;
                if (cache.find_record_by_name(info.name, record_index)) record = &cache.records[record_index];
            }
            if (record) { found = true; complex = (record->flags & CompactCache::kComplex) != 0; }
        }
        if (found && !complex) {
            std::error_code ec;
            filesystem::remove_owned_file(page_info_path(info));
        }
    }
}

bool ProjectInfo::write_page_info(const TrackedInfo& info, const std::set<std::string>& dependencies, const std::set<std::string>& reqs, std::size_t pagination_pages, const std::map<std::string,std::string>& snapshots, const SidecarObservation* observation,
                                  const ReadObservations* observed,
                                  const PageSiteRecord* site,
                                  const std::map<std::string, filesystem::DependencyStatus>* observed_status) const {
#ifndef _WIN32
    std::string content_name = content_relative_fast(info);
    if (content_name.empty()) content_name = relative(content_path(info));
    std::string output_name = output_relative_fast(info);
    if (output_name.empty()) output_name = relative(output_path(info));
#else
    const std::string content_name = relative(content_path(info));
    const std::string output_name = relative(output_path(info));
#endif
    std::string output_extension = info.output_ext_value().empty() ? config.output_ext : info.output_ext_value();
    std::transform(output_extension.begin(), output_extension.end(), output_extension.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    const bool effective_minify = info.minify_value().has_value()
        ? *info.minify_value()
        : config.minify_exts.count(output_extension) != 0;
    const ReadObservations* observed_pointer = observed;
    const bool authoritative_eligible = authoritative_metadata_ && info_pack_enabled() && !config.strict_values &&
        compact_record_eligible(info, dependencies, reqs, observation, observed_pointer, site);
    if (authoritative_eligible) {
        auto now = std::chrono::system_clock::now().time_since_epoch();
        auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(now).count();
        filesystem::DependencyStatus stamp;
        stamp.exists = true;
        stamp.mtime.seconds = static_cast<std::int64_t>(ns / 1000000000ll);
        stamp.mtime.nanoseconds = static_cast<std::uint32_t>(ns % 1000000000ll);
        if (stamp.mtime.nanoseconds > 999999999u) stamp.mtime.nanoseconds = 0;
        const bool appended = append_pack_record(info, std::string{}, dependencies, reqs, content_name, output_name,
                                                 effective_minify, observation, observed_pointer, site, &stamp);
        test_crash_point("page-info", info.name);
        return appended;
    }
    std::string pagination_template;
    std::string pagination_separator;
    std::size_t pagination_items_per_page = 0;
    if (info.paginate_value().has_value()) {
        pagination_items_per_page = info.paginate_value()->items_per_page;
        const fs::path content = content_path(info);
        const fs::path template_path = info.paginate_value()->template_path.has_value()
            ? (root / *info.paginate_value()->template_path).lexically_normal()
            : content.parent_path() / (content.stem().generic_string() + ".paginate.html");
        pagination_template = relative(template_path);
        if (info.paginate_value()->separator_path.has_value()) {
            pagination_separator = relative((root / *info.paginate_value()->separator_path).lexically_normal());
        } else {
            const fs::path candidate = content.parent_path() / (content.stem().generic_string() + ".separator.html");
            if (filesystem::path_exists(candidate)) pagination_separator = relative(candidate);
        }
    }
    std::size_t estimated_size = 240 + info.name.size() + info.title.size() + info.template_path.size() + content_name.size() + output_name.size() + pagination_template.size() + pagination_separator.size();
    for (const auto& dependency : dependencies) estimated_size += dependency.size() + 10;
    for (const auto& requirement : reqs) estimated_size += requirement.size() + 10;

    std::string output;
    output.reserve(estimated_size);
    output += "{\n  \"name\": \"";
    json::Document::append_escaped_string(output, info.name);
    output += "\",\n  \"title\": \"";
    json::Document::append_escaped_string(output, info.title);
    output += "\",\n  \"template\": \"";
    json::Document::append_escaped_string(output, info.template_path);
    output += "\",\n  \"content\": \"";
    json::Document::append_escaped_string(output, content_name);
    output += "\",\n  \"output\": \"";
    json::Document::append_escaped_string(output, output_name);
    output += "\",\n  \"minify\": ";
    output += effective_minify ? "true" : "false";
    output += ",\n  \"minify-version\": ";
    output += std::to_string(effective_minify ? minify::format_version : 0);
    output += ",\n  \"pagination\": ";
    output += info.paginate_value().has_value() ? "true" : "false";
    output += ",\n  \"pagination-items-per-page\": ";
    output += std::to_string(pagination_items_per_page);
    output += ",\n  \"pagination-template\": \"";
    json::Document::append_escaped_string(output, pagination_template);
    output += "\",\n  \"pagination-separator\": \"";
    json::Document::append_escaped_string(output, pagination_separator);
    output += "\",\n  \"pagination-pages\": ";
    output += std::to_string(pagination_pages);
    const std::string hooks_signature = build_script_signature(info);
    if(!hooks_signature.empty()) {output += ",\n  \"build-hooks\": \"";json::Document::append_escaped_string(output,hooks_signature);output += "\"";}
    output += ",\n  \"project-fingerprint\": \"";
    if (dependencies.count(".nift/project.fingerprint") != 0)
        json::Document::append_escaped_string(output,
            filesystem::read_file_checked(root / ".nift/project.fingerprint").value_or(std::string{}));
    output += "\",\n  \"hierarchy-fingerprint\": \"";
    if (dependencies.count(".nift/hierarchy.fingerprint") != 0)
        json::Document::append_escaped_string(output, refresh_hierarchy_fingerprint());
    output += "\",\n  \"dependencies\": [";

    if (!dependencies.empty()) output.push_back('\n');
    std::size_t index = 0;
    for (const auto& dependency : dependencies) {
        output += "    \"";
        json::Document::append_escaped_string(output, dependency);
        output.push_back('\"');
        if (++index != dependencies.size()) output.push_back(',');
        output.push_back('\n');
    }
    if (!dependencies.empty()) output += "  ";
    output += "],\n  \"reqs\": [";
    if (!reqs.empty()) output.push_back('\n');
    index = 0;
    for (const auto& requirement : reqs) {
        output += "    \"";
        json::Document::append_escaped_string(output, requirement);
        output.push_back('\"');
        if (++index != reqs.size()) output.push_back(',');
        output.push_back('\n');
    }
    if (!reqs.empty()) output += "  ";
    output += "],\n  \"dependency-hashes\": {";
    std::size_t hash_index = 0;
    for (const auto& [path, hash] : snapshots) {
        if (hash_index++) output += ",";
        output += "\n    \"";
        json::Document::append_escaped_string(output, path);
        output += "\": \"" + hash + "\"";
    }
    output += "\n  }";
    if (observed && !observed->empty()) append_read_observations(output, *observed);
    // feature-site-dx (review R1, round 2 B1): the unknown-value count is
    // always written (0 included) so strict-values can tell "verified clean"
    // from "built before tracking"; warnings only when non-empty.
    if (site)
        output += ",\n  \"site-unknown-values\": " + std::to_string(site->unknown_values);
    if (site && !site->warnings.empty()) {
        output += ",\n  \"site-warnings\": [";
        for (std::size_t i = 0; i < site->warnings.size(); ++i) {
            output += i ? ",\n    \"" : "\n    \"";
            json::Document::append_escaped_string(output, site->warnings[i]);
            output += "\"";
        }
        output += "\n  ]";
    }
    if(observation){
        output += ",\n  \"sidecar-state\": {\"version\":1,\"platform\":\"";
        output += sidecar_platform();
        output += "\",\"present\":";output += observation->present?"true":"false";
        output += ",\"bytes-hex\":\"";output += sidecar_hex(observation->bytes);
        output += "\",\"declaration-indices\":[";
        std::size_t position=0;bool first=true;
        for(const auto& dependency:dependencies){
            if(observation->declarations.count(dependency)){
                if(!first)output.push_back(',');
                first=false;output+=std::to_string(position);
            }
            ++position;
        }
        output += "]}";
    }
    if (const std::string_view engine = nift::flags::resolved_template_engine(config.template_engine); engine != "legacy") {
        output += ",\n  \"template-engine\": \"";
        json::Document::append_escaped_string(output, std::string(engine));
        output += "\"";
    }
    if (config.incremental_mode == "hybrid" || config.incremental_mode == "hybrid-exp") {
        std::string stamps;
        bool first = true;
        const HybridStampText unavailable = unavailable_hybrid_stamp();
        for (const auto& dependency : dependencies) {
            if (!first) stamps.push_back(';');
            first = false;
            const fs::path dependency_path = (root / dependency).lexically_normal();
            const auto status = filesystem::dependency_status(dependency_path);
            bool certified = status.exists && !status.error && status.is_regular;
            if (certified) {
                bool metadata_matches_observation = false;
                if (observed_status) {
                    const auto observed_it = observed_status->find(dependency);
                    if (observed_it != observed_status->end() && observed_it->second.exists &&
                        !observed_it->second.error && observed_it->second.is_regular &&
                        encode_hybrid_stamp_text(observed_it->second) == encode_hybrid_stamp_text(status))
                        metadata_matches_observation = true;
                }
                if (!metadata_matches_observation) {
                    const auto snapshot = snapshots.find(dependency);
                    if (snapshot == snapshots.end() ||
                        std::to_string(filesystem::hash_path(dependency_path)) != snapshot->second)
                        certified = false;
                }
            }
            if (certified) append_hybrid_stamp_text(stamps, encode_hybrid_stamp_text(status));
            else append_hybrid_stamp_text(stamps, unavailable);
        }
        output += ",\n  \"hybrid-stamps\": \"";
        json::Document::append_escaped_string(output, stamps);
        output += "\"";
    }
    output += "\n}\n";

    // Certification metadata uses the existing atomic readonly replacement.
    if (!filesystem::write_readonly_file(info_path(info), output, fs::perms::owner_read | fs::perms::group_read | fs::perms::others_read, !partial_tracked_)) return false;
    (void)append_pack_record(info, output, dependencies, reqs, content_name, output_name, effective_minify, observation, observed_pointer, site);
    test_crash_point("page-info", info.name);
    return true;
}

// D-020 per-page failure transaction. What one attempt did, so a failure can
// leave the page consistent (last-good outputs, old outputs restored for
// scripted pages) and dirty (a failure record), and so Nift-owned write
// failures (I/O, not ordinary errors) keep .nift/.unfinished.
struct ProjectInfo::PageAttempt {
    std::size_t previous_pages = 0;      // pagination count of the last build
    std::size_t written_pages = 0;       // outputs this attempt (over)wrote
    bool scripted = false;               // runs user scripts that may write outputs
    bool io_failure = false;             // a Nift-owned derived write failed
    std::vector<std::pair<fs::path, std::optional<fs::path>>> backups; // output -> last-good copy
};

fs::path ProjectInfo::failed_pages_path() const { return root / ".nift/failed.json"; }

namespace {
// Reads .nift/failed.json:
//   {"failed": ["<tracked name>", ...], "pending": ["<tracked name>", ...]}
// "pending" is optional (older files contain only "failed"). Returns false when
// the file exists but is not exactly that shape (damaged).
bool read_failed_list(const fs::path& path, std::unordered_set<std::string>& names,
                      std::unordered_set<std::string>* pending) {
    names.clear();
    if (pending) pending->clear();
    if (!filesystem::path_exists(path)) return true;
    json::Document document;
    std::string error;
    if (!load_json_file(path, document, error) || !document.is_object() ||
        !document.has("failed") || !document["failed"].is_array())
        return false;
    for (const auto& value : document["failed"].array) {
        if (!value.is_string()) { names.clear(); if (pending) pending->clear(); return false; }
        names.insert(value.string);
    }
    if (pending && document.has("pending")) {
        if (!document["pending"].is_array()) { names.clear(); pending->clear(); return false; }
        for (const auto& value : document["pending"].array) {
            if (!value.is_string()) { names.clear(); pending->clear(); return false; }
            pending->insert(value.string);
        }
    }
    return true;
}

std::string page_list_json(const std::unordered_set<std::string>& failed,
                           const std::unordered_set<std::string>& pending) {
    auto write_array = [](std::string& out, const char* key,
                          const std::unordered_set<std::string>& names, bool comma) {
        if (comma) out += ",\n";
        out += "  \"";
        out += key;
        out += "\": [";
        std::set<std::string> sorted(names.begin(), names.end());
        std::size_t index = 0;
        for (const auto& name : sorted) {
            out += index++ ? ",\n    \"" : "\n    \"";
            json::Document::append_escaped_string(out, name);
            out += "\"";
        }
        out += sorted.empty() ? "]" : "\n  ]";
    };
    std::string output = "{\n";
    write_array(output, "failed", failed, false);
    if (!pending.empty()) write_array(output, "pending", pending, true);
    output += "\n}\n";
    return output;
}

// Puts a backed-up last-good output back. A symlinked output is written back
// THROUGH the link (the build's own write-through semantics, so the link and
// its external target are both preserved); a regular one is atomically
// renamed back.
bool restore_output(const fs::path& backup, const fs::path& path, bool recover_stale_temporaries) {
    std::error_code ec;
    if (fs::is_symlink(fs::symlink_status(path, ec)) && !ec) {
        const auto bytes = filesystem::read_file_checked(backup);
        const fs::perms mode = filesystem::file_permissions(backup);
        const bool ok = bytes && filesystem::write_direct_file(path, *bytes,
            mode == fs::perms::unknown ? fs::perms::owner_read | fs::perms::group_read | fs::perms::others_read : mode,
            recover_stale_temporaries);
        filesystem::remove_owned_file(backup);
        return ok;
    }
    return filesystem::replace_file_atomic(backup, path);
}
} // namespace

void ProjectInfo::load_failed_pages() {
    failed_pages_dirty_ = false;
    if (!read_failed_list(failed_pages_path(), failed_pages_, &pending_pages_)) {
        // Damaged list: conservatively treat every tracked page as failed (a
        // full rebuild) and rewrite the list on the next build.
        failed_pages_.clear();
        pending_pages_.clear();
        for (const auto& info : tracked) failed_pages_.insert(info.name);
        failed_pages_dirty_ = true;
    }
}

bool ProjectInfo::save_failed_pages(const std::unordered_set<std::string>& succeeded,
                                    const std::unordered_set<std::string>& failed,
                                    const std::unordered_set<std::string>& pending) {
    // Merge with the lists as they are on disk now (a long-lived ProjectInfo,
    // such as the automation API's, must not overwrite entries another process
    // recorded), apply this build's outcome, and drop names no longer tracked.
    std::unordered_set<std::string> merged_failed, merged_pending;
    if (!read_failed_list(failed_pages_path(), merged_failed, &merged_pending)) {
        if (partial_tracked_) return false;
        for (const auto& info : tracked) merged_failed.insert(info.name);
        merged_pending.clear();
    }
    for (const auto& name : succeeded) { merged_failed.erase(name); merged_pending.erase(name); }
    merged_failed.insert(failed.begin(), failed.end());
    merged_pending.insert(pending.begin(), pending.end());
    if (!partial_tracked_) {
        for (auto it = merged_failed.begin(); it != merged_failed.end();)
            it = find(*it) ? std::next(it) : merged_failed.erase(it);
        for (auto it = merged_pending.begin(); it != merged_pending.end();)
            it = find(*it) ? std::next(it) : merged_pending.erase(it);
    }
    failed_pages_ = merged_failed;
    pending_pages_ = merged_pending;
    failed_pages_dirty_ = false;
    const fs::path path = failed_pages_path();
    if (merged_failed.empty() && merged_pending.empty()) return filesystem::remove_owned_file(path);
    return filesystem::write_readonly_file(path, page_list_json(merged_failed, merged_pending));
}

bool ProjectInfo::prune_failed_pages() {
    if (partial_tracked_) return true;
    // Keeps "absent when empty" and drops untracked names on every build and
    // on untrack/rm/mv, so a re-tracked name starts clean.
    std::unordered_set<std::string> current_failed, current_pending;
    const bool readable = read_failed_list(failed_pages_path(), current_failed, &current_pending);
    if (readable && current_failed.empty() && current_pending.empty()) {
        failed_pages_.clear();
        pending_pages_.clear();
        return true;
    }
    bool stale = !readable;
    for (const auto& name : current_failed) if (!find(name)) stale = true;
    for (const auto& name : current_pending) if (!find(name)) stale = true;
    if (!stale) return true;
    return save_failed_pages({}, {}, {});
}

void ProjectInfo::settle_failed_page(const TrackedInfo& info, const PageAttempt& attempt) {
    bool consistent = !attempt.io_failure;
    if (attempt.scripted) {
        // Put last-good outputs back (through a symlinked output, as the
        // build writes). Page 1 with no last-good version is left as the
        // attempt wrote it (inspectable; the page stays dirty).
        for (const auto& [path, backup] : attempt.backups)
            if (backup && !restore_output(*backup, path, !partial_tracked_)) consistent = false;
    }
    // Pagination pages beyond the last-good set were created by this attempt
    // and never had a last-good version: remove them now, so no later build
    // (or repair) depends on remembering them.
    for (std::size_t page = std::max<std::size_t>(2, attempt.previous_pages + 1); page <= attempt.written_pages; ++page)
        if (!filesystem::remove_owned_file(pagination_output_path(info, page))) consistent = false;
    // Page-info is left as it was (it still describes the last-good output);
    // the page joins the failed list when build_many finishes.
    {
        std::lock_guard<std::mutex> lock(failed_mutex_);
        failed_now_.insert(info.name);
    }
    if (has_build_dependencies)
        for (std::size_t page = 1; page <= std::max({std::size_t(1), attempt.previous_pages, attempt.written_pages}); ++page)
            invalidate_output_caches(pagination_output_path(info, page));
    test_crash_point("page-failed", info.name);
    if (!consistent) mark_unresolved();
}

namespace {
// Pagination page count recorded by a page's last successful build;
// 0 when absent or unreadable.
std::size_t recorded_pagination_pages(const fs::path& page_info) {
    if (!filesystem::path_exists(page_info)) return 0;
    json::Document previous; std::string previous_error;
    if (load_json_file(page_info, previous, previous_error) && previous.is_object() &&
        previous.has("pagination-pages") && previous["pagination-pages"].is_number() &&
        std::isfinite(previous["pagination-pages"].num) && previous["pagination-pages"].num >= 0 &&
        std::floor(previous["pagination-pages"].num) == previous["pagination-pages"].num)
        return static_cast<std::size_t>(previous["pagination-pages"].num);
    return 0;
}
} // namespace

bool ProjectInfo::build_one(TrackedInfo& info, std::optional<BuildError>* out_error, std::vector<std::string>* identities) {
    PageAttempt attempt;
    if (build_cancel::requested()) return false;
    test_cancel_pause("page-start", info.name);
    if (build_cancel::requested()) return false;
    // The previous pagination page count is historical state required for
    // stale-output cleanup: when pagination is removed or its page count
    // decreases, page-2..N outputs from the previous build must be removed.
    // This read is therefore required for every page (a page whose pagination
    // was removed no longer has info.paginate_value() set, so gating the read on the
    // current paginate would silently leave stale pagination outputs). A
    // failed attempt removes the extra pages it created, so page-info's count
    // stays the complete last-good set.
    attempt.previous_pages = recorded_pagination_pages(info_path(info));
    test_crash_point("page-start", info.name);
    // Pages running user scripts (per-file hooks, item scripts, a custom
    // build) can touch their outputs before failing; keep a copy of the
    // last-good outputs for them. Pages without scripts never write before
    // the in-memory render succeeds, so they pay nothing.
    attempt.scripted = !info.build_hooks_value().empty() || !info.pipeline().discovered_hooks.empty();
    if (attempt.scripted) {
        for (std::size_t page = 1; page <= std::max<std::size_t>(1, attempt.previous_pages); ++page) {
            const fs::path path = pagination_output_path(info, page);
            std::optional<fs::path> backup;
            std::error_code ec;
            if (fs::is_regular_file(path, ec) && !ec) {
                backup = filesystem::backup_file(path);
                if (!backup) {
                    for (const auto& [ignored, copy] : attempt.backups) if (copy) filesystem::remove_owned_file(*copy);
                    attempt.backups.clear();
                    attempt.scripted = false; // nothing touched yet
                    report_build_error({info.name, path, 0, "could not preserve the last-good output before running build scripts"}, out_error);
                    settle_failed_page(info, attempt);
                    return false;
                }
            }
            attempt.backups.emplace_back(path, std::move(backup));
        }
    }
    if (build_one_attempt(info, out_error, identities, attempt)) {
        for (const auto& [ignored, copy] : attempt.backups) if (copy) filesystem::remove_owned_file(*copy);
        test_crash_point("page-done", info.name);
        return true;
    }
    if (build_cancel::requested()) {
        // Cancelled page: abandon it without certifying metadata. Restore the
        // last-good scripted outputs and remove new pagination pages, but do
        // not record a build failure; the page remains dirty/pending.
        bool consistent = true;
        if (attempt.scripted) {
            for (const auto& [path, backup] : attempt.backups)
                if (backup && !restore_output(*backup, path, !partial_tracked_)) consistent = false;
        }
        for (std::size_t page = std::max<std::size_t>(2, attempt.previous_pages + 1); page <= attempt.written_pages; ++page)
            if (!filesystem::remove_owned_file(pagination_output_path(info, page))) consistent = false;
        if (has_build_dependencies)
            for (std::size_t page = 1; page <= std::max({std::size_t(1), attempt.previous_pages, attempt.written_pages}); ++page)
                invalidate_output_caches(pagination_output_path(info, page));
        if (!consistent) mark_unresolved();
        return false;
    }
    settle_failed_page(info, attempt);
    return false;
}

bool ProjectInfo::build_one_attempt(TrackedInfo& info, std::optional<BuildError>* out_error, std::vector<std::string>* identities, PageAttempt& attempt) {
    if (build_cancel::requested()) return false;
    const nift::trace::ContextGuard trace_context(info.name);
    std::map<std::string,std::string> snapshots;
    const bool hashing = config.incremental_mode != "modified";
    std::set<std::string> declared;
    BuildError declaration_error;
    if (!load_user_dependencies(info, declared, &declaration_error)) { report_build_error(declaration_error,out_error); return false; }
    if (hashing) for (const auto& path : declared) snapshots[path] = std::to_string(filesystem::hash_path(root/path));
    std::set<std::string> legacy_dependencies;
    std::string legacy_error;
    if(!nift_hooks::run_file_hooks(root,info,"pre",current_hook_mode_,legacy_error,&legacy_dependencies,hashing ? &snapshots : nullptr,&declared)){if(build_cancel::requested())return false;report_build_error({info.name,{},0,legacy_error},out_error);return false;}
    if(build_cancel::requested())return false;

    // The previous pagination page count is historical state required for
    // stale-output cleanup: when pagination is removed or its page count
    // decreases, page-2..N outputs from the previous build must be removed.
    // This read is therefore required for every page (a page whose pagination
    // was removed no longer has info.paginate_value() set, so gating the read on the
    // current paginate would silently leave stale pagination outputs).
    const std::size_t previous_pagination_pages = attempt.previous_pages;
    const fs::path content = content_path(info);

    ProjectInfoHost host(*this);
    host.page_content_path = content.lexically_normal();
    host.observe_dependencies = hashing;
    host.capture_observation_status = config.incremental_mode == "hybrid" || config.incremental_mode == "hybrid-exp";
    std::set<std::string> hook_dependencies;
    std::set<std::string> hook_reqs;
    ReadObservations hook_observed;
    // CP02: paths a render or build script wrote or removed are its output,
    // not its input; drop observations of them so they cannot rebuild the
    // page forever (e.g. touch(x); exists(x); rm(x)).
    auto absorb_hook_observations=[&](RenderResult& target){
        target.reqs.insert(hook_reqs.begin(),hook_reqs.end());
        target.observed.merge(hook_observed);
        for(const auto& written:target.observed.written){
            const std::string as_dependency=relative(written);
            const std::string as_observation=nift::observe::spell(root,written);
            target.dependencies.erase(as_dependency);
            target.reqs.erase(as_observation);target.observed.absent.erase(as_observation);target.observed.kinds.erase(as_observation);target.observed.unreadable.erase(as_observation);
        }
    };
    auto item_script = [&](const std::string& phase, RenderResult* returned=nullptr) {
        if(build_cancel::requested())return false;
        auto it=info.build_hooks_value().find(phase); std::string path;
        if(it!=info.build_hooks_value().end())path=it->second;
        else {auto found=info.pipeline().discovered_hooks.find(phase);if(found!=info.pipeline().discovered_hooks.end())path=found->second;}
        if(path.empty())return true;
        const fs::path source=(root/path).lexically_normal();
        if(!filesystem::path_within(root,source)||source.extension()!=".f"||!filesystem::file_readable(source)) {report_build_error({info.name,source,0,"build script must be a readable project-local .f file"},out_error);return false;}
        host.build_environment={{"NIFT_HOOK_PHASE",phase},{"NIFT_HOOK_MODE",current_hook_mode_},{"NIFT_HOOK_TARGET",info.name},{"NIFT_HOOK_CONTENT",relative(content)},{"NIFT_HOOK_OUTPUT",relative(output_path(info))},{"NIFT_HOOK_TEMPLATE",info.template_path},{"NIFT_HOOK_ROOT",root.generic_string()}};
        // Script writes are recovery-relevant even if it later fails.
        mark_mutation();
        const auto source_bytes = filesystem::read_file(source);
        host.observe_dependency(source, source_bytes);
        RenderResult rr;
        // Explicit opt-in: run build scripts on the VM with the same PageObserver,
        // path policy and write guard as the legacy build. Website rendering
        // (templates and content) stays on the legacy engine (D-053).
        const char* vm_build = std::getenv("NIFT_VM_BUILD_SCRIPTS");
        if (vm_build && *vm_build && std::string(vm_build) != "0") {
            nift::build::VmBuildHost vm_host(host, rr, info.name, true, &host.build_environment);
            int vm_exit = 0;
            // Legacy Parser::run_script leaves script_cmd_ at its "<repl>"
            // default for build scripts; keep the invocation binding equal.
            if (nift::rt::run_script_on_vm(source_bytes, source, "<repl>", {}, vm_exit, &vm_host.env)) {
                if (vm_exit != 0) {
                    if(build_cancel::requested())return false;
                    report_build_error({info.name, source, 0, "build script failed on the VM"}, out_error);
                    return false;
                }
                rr.ok = true;
            } else {
                Parser script(host,info);
                rr=script.run_script(source_bytes,source,true);
            }
        } else {
            Parser script(host,info);
            rr=script.run_script(source_bytes,source,true);
        }
        if(!rr.ok){if(build_cancel::requested())return false;report_build_error(rr.error,out_error);return false;}
        hook_dependencies.insert(relative(source));hook_dependencies.insert(rr.dependencies.begin(),rr.dependencies.end());
        // CP02: dynamic reads in build scripts invalidate the page like reads in it.
        hook_reqs.insert(rr.reqs.begin(),rr.reqs.end());hook_observed.merge(rr.observed);
        if(returned)*returned=std::move(rr);
        return true;
    };
    if(!item_script("pre-build"))return false;
    if(build_cancel::requested())return false;
    std::error_code content_status_error;
    const fs::file_status content_status = content_root_absent_ ? fs::file_status(fs::file_type::not_found) : fs::status(content, content_status_error);
    const bool content_exists = !content_root_absent_ && !content_status_error && fs::exists(content_status);
    if (!content_exists && !config.optional_content) {
        report_build_error({info.name, content, 0, "content file does not exist"}, out_error);
        return false;
    }

    const bool custom=info.build_hooks_value().count("build")||info.pipeline().discovered_hooks.count("build");
    RenderResult result;
    PageSiteRecord site_record;
    if(custom){attempt.written_pages=1;if(!item_script("build",&result))return false;if(build_cancel::requested())return false;if(filesystem::path_exists(content))result.dependencies.insert(relative(content));}
    else {
        // Parse inline metadata and render from the same observed bytes.
        // Hooks still read after any preceding hook edits.
        host.use_render_source_snapshot = hashing;
        Parser parser(host,info);result=parser.render();
        host.use_render_source_snapshot = false;
        auto warnings=parser.site_warnings();
        site_record.unknown_values=parser.site_unknown_values();
        for(const auto& w:warnings)site_record.warnings.push_back(relative(w.source_file)+":"+std::to_string(w.line)+":"+std::to_string(w.column)+": "+w.message+" ["+w.kind+"]");
        // The latest attempt's warnings replace an earlier attempt's (no duplicates on retry).
        {std::lock_guard<std::mutex> lock(site_warning_mutex_);if(warnings.empty())site_warnings_by_page_.erase(info.name);else site_warnings_by_page_[info.name]=std::move(warnings);}
    }
    result.dependencies.insert(hook_dependencies.begin(),hook_dependencies.end());
    result.dependencies.insert(legacy_dependencies.begin(),legacy_dependencies.end());
    if (!result.ok) { if(build_cancel::requested())return false; report_build_error(result.error, out_error); return false; }
    if (build_cancel::requested()) return false;
    absorb_hook_observations(result);
    if (content_root_absent_ && !content_root_relative_.empty()) {
        result.observed.absent.insert(content_root_relative_);
    } else if (!content_exists && config.optional_content) {
        result.observed.absent.insert(nift::observe::spell(root, content));
    }
    SidecarObservation authoritative_sidecar;
    if (!load_user_dependencies(info, result.dependencies, &result.error, &authoritative_sidecar)) { report_build_error(result.error, out_error); return false; }
    // Decide raciness now, before outputs and post-build hooks are written:
    // files Nift writes after rendering are not edits the render could miss.

    const fs::path output = output_path(info);
    const std::string extension = info.output_ext_value().empty() ? config.output_ext : info.output_ext_value();
    std::string normalized_extension = extension;
    std::transform(normalized_extension.begin(), normalized_extension.end(), normalized_extension.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    const bool should_minify = info.minify_value().has_value()
        ? *info.minify_value()
        : config.minify_exts.count(normalized_extension) != 0;
    if (should_minify && !custom) {
        minify::Format format;
        if (!minify::format_for_extension(extension, format)) {
            report_build_error({info.name, output, 0, "no minifier is available for output extension " + extension}, out_error);
            return false;
        }
        auto minify_output = [&](std::string& page_output) {
            std::string minified, minify_error;
            if (!minify::run(format, page_output, minified, minify_error)) {
                report_build_error({info.name, output, 0, "minification failed" +
                                    (minify_error.empty() ? std::string() : ": " + minify_error)}, out_error);
                return false;
            }
            page_output = std::move(minified);
            return true;
        };
        if (!result.pagination_outputs.empty()) {
            for (auto& page_output : result.pagination_outputs) if (!minify_output(page_output)) return false;
            result.output = result.pagination_outputs.front();
        } else if (!minify_output(result.output)) return false;
    }

    // Outputs deterministically preserve the source content file's permissions
    // (an executable script stays executable; a normal content file keeps its
    // ordinary mode), falling back to read-only when the source mode cannot be
    // read. `info`-metadata writes keep the default read-only mode.
    fs::perms output_mode = content_exists ? content_status.permissions() : fs::perms::unknown;
    if (output_mode == fs::perms::unknown || output_mode == fs::perms::none)
        output_mode = fs::perms::owner_read | fs::perms::group_read | fs::perms::others_read;

    // First recovery-relevant derived mutation of this page (outputs). The
    // flag is set BEFORE the write: an interruption during the write is
    // precisely the case the marker must protect.
    test_cancel_pause("page-rendered", info.name);
    if (build_cancel::requested()) return false;
    test_crash_point("page-rendered", info.name);
    mark_mutation();
    attempt.written_pages = std::max<std::size_t>(1, result.pagination_outputs.size());
    if (!custom) {
        // Test seam: a torn in-place output write (half the bytes, then kill).
        static const char* const crash = std::getenv("NIFT_TEST_CRASH_AT");
        if (crash && (std::string(crash) == "page-output-partial" || std::string(crash) == "page-output-partial:" + info.name)) {
            const std::string& first = result.pagination_outputs.empty() ? result.output : result.pagination_outputs.front();
            filesystem::write_direct_file(output, first.substr(0, first.size() / 2), output_mode, !partial_tracked_);
            test_crash_point("page-output-partial", info.name);
        }
    }
    if(custom) {
        std::error_code ec;
        if(!filesystem::path_within(root,output)||!fs::is_regular_file(output,ec)||ec){report_build_error({info.name,output,0,"custom build did not produce the tracked output file"},out_error);return false;}
    } else if (!result.pagination_outputs.empty()) {
        std::vector<std::pair<fs::path, std::string>> page_files;
        page_files.reserve(result.pagination_outputs.size());
        for (std::size_t page = 1; page <= result.pagination_outputs.size(); ++page)
            page_files.emplace_back(pagination_output_path(info, page), result.pagination_outputs[page - 1]);
        if (!filesystem::write_direct_files(page_files, output_mode, !partial_tracked_)) {
            attempt.io_failure = true;
            report_build_error({info.name, output, 0, "failed to commit generated pagination outputs"}, out_error);
            return false;
        }
    } else if (!filesystem::write_direct_file(output, result.output, output_mode, !partial_tracked_)) {
        attempt.io_failure = true;
        report_build_error({info.name, output, 0, "failed to write generated output"}, out_error);
        return false;
    }

    test_crash_point("page-output", info.name);
    test_cancel_pause("page-output", info.name);
    if (build_cancel::requested()) return false;
    if(!item_script("post-build"))return false;
    if(!nift_hooks::run_file_hooks(root,info,"post",current_hook_mode_,legacy_error,&legacy_dependencies,hashing ? &snapshots : nullptr,&result.dependencies)){if(build_cancel::requested())return false;report_build_error({info.name,{},0,legacy_error},out_error);return false;}
    if (build_cancel::requested()) return false;
    if(custom){std::error_code ec;if(!filesystem::path_within(root,output)||!fs::is_regular_file(output,ec)||ec){report_build_error({info.name,output,0,"custom post-build removed the tracked output"},out_error);return false;}}
    if (!custom) {
        for (std::size_t page = 1; page <= std::max<std::size_t>(1,result.pagination_outputs.size()); ++page) {
            const auto generated = pagination_output_path(info,page);
            std::error_code ec;
            if (!fs::is_regular_file(generated,ec) || ec) {
                report_build_error({info.name,generated,0,"post-build removed a tracked output; metadata was not certified"},out_error);
                return false;
            }
        }
    }
    for(const auto& hook:info.build_hooks_value())if(hook.first.find(' ')!=std::string::npos)hook_dependencies.insert(relative((root/hook.second).lexically_normal()));
    result.dependencies.insert(hook_dependencies.begin(),hook_dependencies.end());
    result.dependencies.insert(legacy_dependencies.begin(),legacy_dependencies.end());
    absorb_hook_observations(result);
    if (hashing) {
        std::string conflict;
        const auto observations = host.dependency_observations(conflict);
        for (const auto& path : host.dependency_conflicts()) if (result.dependencies.count(path)) { report_build_error({info.name,root/path,0,"dependency observed at multiple versions; retry build"},out_error); return false; }
        for (const auto& [path, hash] : observations) {
            if (!result.dependencies.count(path)) continue; // FileValue does not implicitly declare dependencies.
            auto it = snapshots.find(path);
            if (it != snapshots.end() && it->second != hash) { report_build_error({info.name,root/path,0,"dependency changed during build; retry build"},out_error); return false; }
            snapshots[path] = hash;
        }
        for (const auto& path : result.dependencies) {
            auto it = snapshots.find(path);
            if (it == snapshots.end()) snapshots[path] = std::to_string(current_hash_cached(root/path));
            else if (declared.count(path) && it->second != std::to_string(filesystem::hash_path(root/path))) { report_build_error({info.name,root/path,0,"declared dependency changed during build; retry build"},out_error); return false; }
        }
    }
    if (config.incremental_mode != "modified") {
        for (const auto& dependency : result.dependencies) {
            const fs::path dependency_path = root / dependency;
            if (!filesystem::path_exists(dependency_path)) continue;
            const auto known = hashing ? snapshots.find(dependency) : decltype(snapshots)::const_iterator{};
            if (hashing && known != snapshots.end()) {
                char* end = nullptr;
                const std::uint64_t parsed = static_cast<std::uint64_t>(std::strtoull(known->second.c_str(), &end, 10));
                if (end != known->second.c_str() && *end == '\0')
                    refresh_hash_once(dependency_path, &parsed);
                else
                    refresh_hash_once(dependency_path);
            } else {
                refresh_hash_once(dependency_path);
            }
        }
    }

    const std::size_t new_pagination_pages = result.pagination_outputs.size();
    const std::size_t keep_pages = std::max<std::size_t>(1, new_pagination_pages);
    for (std::size_t page = keep_pages + 1; page <= previous_pagination_pages; ++page) {
        const fs::path stale = pagination_output_path(info, page);
        if (!filesystem::remove_owned_file(stale)) {
            attempt.io_failure = true;
            report_build_error({info.name, stale, 0, "failed to remove stale pagination output"}, out_error);
            return false;
        }
    }

    test_crash_point("page-post", info.name);
    test_cancel_pause("page-post", info.name);
    if (build_cancel::requested()) return false;
    fs::path sidecar_path=content_path(info);sidecar_path.replace_extension(".deps.json");
    bool certificate_valid=false;
    if(authoritative_sidecar.present){
        const auto current=filesystem::read_file_checked(sidecar_path);
        certificate_valid=current&&*current==authoritative_sidecar.bytes;
    }else certificate_valid=!filesystem::path_exists(sidecar_path);
    // Later hook changes suppress only the new certificate, preserving E2 behavior.
    std::map<std::string, filesystem::DependencyStatus> observed_status;
    if (host.capture_observation_status) observed_status = host.dependency_status_observations();
    if (!write_page_info(info, result.dependencies, result.reqs, new_pagination_pages, snapshots, certificate_valid?&authoritative_sidecar:nullptr, &result.observed, &site_record, &observed_status)) {
        attempt.io_failure = true;
        report_build_error({info.name, info_path(info), 0, "failed to write page build metadata"}, out_error);
        return false;
    }

    if(identities) try {
        identities->insert(identities->end(),result.dependencies.begin(),result.dependencies.end());
        identities->push_back(relative(info_path(info)));
        identities->push_back(relative(content_path(info)));
        identities->push_back(relative(output_path(info)));
        if(!info.template_path.empty())identities->push_back(relative(root/info.template_path));
        identities->push_back(relative(sidecar_path));
    } catch (...) { identities->clear(); /* Optional discovery cannot fail a consumer. */ }
    if (has_build_dependencies) {
        for (std::size_t page = 1; page <= std::max({std::size_t(1),previous_pagination_pages,new_pagination_pages}); ++page)
            invalidate_output_caches(pagination_output_path(info,page));
    }
    return true;
}

int ProjectInfo::build_many(const std::vector<BuildJob>& initial_jobs, bool targeted, bool full_detail, std::size_t requested_count,
                            bool record_unfinished_pending, bool defer_delta_compaction) {
    last_build_settled_ = false;
    content_root_absent_ = false;
    content_root_prefix_.clear();
    content_root_relative_.clear();
    if (config.optional_content) {
        const fs::path content_root = (root / config.content_dir).lexically_normal();
        std::error_code content_ec;
        const fs::file_status content_status = fs::status(content_root, content_ec);
        const bool absent = !content_ec ? content_status.type() == fs::file_type::not_found
                                        : (content_ec == std::errc::no_such_file_or_directory || content_ec == std::errc::not_a_directory);
        content_root_absent_ = absent;
        if (content_root_absent_) {
#ifndef _WIN32
            content_root_prefix_ = content_root.native();
            if (!content_root_prefix_.empty() && content_root_prefix_.back() != '/')
                content_root_prefix_.push_back('/');
#else
            content_root_prefix_ = content_root.generic_string();
            if (!content_root_prefix_.empty() && content_root_prefix_.back() != '/')
                content_root_prefix_.push_back('/');
#endif
            content_root_relative_ = nift::observe::spell(root, content_root);
        }
    }
    const bool content_root_started_absent = content_root_absent_;
    mem_stat("build_many:enter");
    if (!partial_tracked_) ensure_info_pack_loaded();
    mem_stat("build_many:after-info-pack");
    { std::lock_guard<std::mutex> lock(output_listing_mutex_); output_dir_listings_.clear(); }
    std::vector<BuildJob> expanded_jobs;
    if(has_build_dependencies) {
        expanded_jobs=initial_jobs;
        auto& jobs=expanded_jobs;
        std::unordered_set<std::string> included;included.reserve(jobs.size());
        for(const auto& job:jobs)included.insert(job.info->name);
        if(!targeted)for(auto& info:tracked)if(included.insert(info.name).second)jobs.push_back({&info,{},true});
        DependencyStatusCache prerequisite_cache;
        // Iterate closure; up-to-date prerequisites require no execution.
        for(std::size_t i=0;i<jobs.size();++i) {
            if ((i & 1023u) == 0 && build_cancel::requested()) break;
            for(const auto& name:jobs[i].info->pipeline().depends) {
                auto* prerequisite=find(name);
                if(!prerequisite){console::error("unknown build prerequisite '"+name+"'");return 1;}
                if(included.insert(name).second){auto reasons=build_reasons(*prerequisite,&prerequisite_cache);const bool clean=reasons.empty();jobs.push_back({prerequisite,std::move(reasons),clean});}
            }
        }
    }
    const auto& jobs=has_build_dependencies?expanded_jobs:initial_jobs;
    last_build_affected.clear();
    if (jobs.empty()) {
        last_build_settled_ = true;
        if (info_pack_enabled() && dir_snapshot_loaded_ && dir_snapshot_mismatch_.load() && !targeted) {
            std::vector<std::string> extra;
            { std::lock_guard<std::mutex> lock(dir_snapshot_mismatch_mutex_); extra.assign(dir_snapshot_mismatch_parents_.begin(), dir_snapshot_mismatch_parents_.end()); }
            refresh_dir_snapshot(false, extra);
        }
        print_outstanding_warning_summary({});
        if (!console::build_quiet()) {
            std::lock_guard<std::mutex> lock(console::output_mutex);
            if (targeted) return 1;
            std::cout << console::good("✓") << ' ' << requested_count << " tracked "
                      << (requested_count == 1 ? "file is" : "files are") << " up to date\n";
        }
        return 0;
    }
    const unsigned hardware = std::max(1u, std::thread::hardware_concurrency());
    std::size_t thread_count = config.build_threads < 0 ? static_cast<std::size_t>(-static_cast<long long>(config.build_threads)) * hardware : (config.build_threads == 0 ? hardware : static_cast<std::size_t>(config.build_threads));
    thread_count = std::max<std::size_t>(1, std::min(thread_count, jobs.size()));
    if (partial_tracked_) thread_count = 1;
    // Per-file hooks run the native Parser (process-global env context), so
    // any affected file with hooks serializes the build to keep hooks safe
    // and their output readable.
    bool any_file_hooks = false;
    for (const auto& job : jobs) {
        for(const auto& hook:job.info->build_hooks_value()) if(hook.first.find(' ')!=std::string::npos) any_file_hooks=true;
        if (!job.info->build_hooks_value().empty() || !job.info->pipeline().discovered_hooks.empty()) {
            // A per-page hook can create content/sidecars after build start; keep
            // the ordinary per-page reads so optional-content absence is not
            // cached across such a mutation.
            content_root_absent_ = false;
            content_root_prefix_.clear();
        }
    }
    if (any_file_hooks) thread_count = 1;

    std::atomic<std::size_t> next{0};
    std::atomic<std::size_t> completed{0};
    std::vector<unsigned char> succeeded(jobs.size(), 0);
    std::vector<std::unique_ptr<BuildError>> errors(jobs.size());
    std::vector<std::vector<std::string>> discovered;
    BuildProgress progress(jobs.size(), completed);

    std::vector<std::vector<std::size_t>> dependents;
    std::vector<std::size_t> pending;
    std::vector<unsigned char> blocked,executed,prerequisite_executed;
    std::vector<std::size_t> ready;
    std::size_t ready_cursor=0;
    std::mutex scheduler_mutex;
    std::condition_variable scheduler_cv;
    std::size_t remaining=jobs.size();
    const bool scheduler_stats=std::getenv("NIFT_TEST_BUILD_DAG_STATS")!=nullptr;
    const auto planning_started=scheduler_stats?std::chrono::steady_clock::now():std::chrono::steady_clock::time_point{};
    std::size_t edge_count=0,active=0,peak_active=0,peak_ready=0,blocked_count=0,wakeups=0;
    std::int64_t lock_wait_ns=0;
    struct QueueSample {std::size_t completed, ready, active;std::int64_t elapsed_ns;};
    std::vector<QueueSample> queue_samples;
    const std::size_t sample_stride=std::max<std::size_t>(1, jobs.size()/32);

    if(has_build_dependencies) {
        dependents.resize(jobs.size());pending.resize(jobs.size());blocked.resize(jobs.size());ready.reserve(jobs.size());executed.resize(jobs.size());prerequisite_executed.resize(jobs.size());
        for(std::size_t i=0;i<jobs.size();++i)executed[i]=!jobs[i].validation_only;
        std::unordered_map<std::string,std::size_t> index;index.reserve(jobs.size());
        for(std::size_t i=0;i<jobs.size();++i)index.emplace(jobs[i].info->name,i);
        for(std::size_t i=0;i<jobs.size();++i)for(const auto& name:jobs[i].info->pipeline().depends){auto found=index.find(name);if(found!=index.end()){dependents[found->second].push_back(i);++pending[i];++edge_count;}}
        for(std::size_t i=0;i<jobs.size();++i)if(!pending[i])ready.push_back(i);
    }
    peak_ready=ready.size();
    if(scheduler_stats&&has_build_dependencies) {queue_samples.reserve(34);queue_samples.push_back({0,ready.size(),0,0});}
    const auto planning_ns=scheduler_stats?std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now()-planning_started).count():0;
    auto complete_job=[&](std::size_t index) {
        ++completed;
        if(!has_build_dependencies)return;
        std::lock_guard<std::mutex> lock(scheduler_mutex);
        --remaining;
        if(scheduler_stats)--active;
        for(auto dependent:dependents[index]){
            prerequisite_executed[dependent]=prerequisite_executed[dependent]||executed[index]||prerequisite_executed[index];
            if(!succeeded[index]){if(!blocked[dependent])++blocked_count;blocked[dependent]=1;errors[dependent]=std::make_unique<BuildError>(BuildError{jobs[dependent].info->name,{},0,"blocked because prerequisite '"+jobs[index].info->name+"' failed"});}
            if(--pending[dependent]==0)ready.push_back(dependent);
        }
        if(scheduler_stats) {
            peak_ready=std::max(peak_ready,ready.size()-ready_cursor);
            const auto finished=jobs.size()-remaining;
            if(finished==jobs.size()||finished/sample_stride>queue_samples.back().completed/sample_stride)
                queue_samples.push_back({finished,ready.size()-ready_cursor,active,std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now()-planning_started).count()});
        }
        scheduler_cv.notify_all();
    };
    auto worker = [&] {
        DependencyStatusCache worker_cache;
        while (true) {
            if (build_cancel::requested()) break;
            std::size_t index;
            if(has_build_dependencies){const auto lock_started=scheduler_stats?std::chrono::steady_clock::now():std::chrono::steady_clock::time_point{};std::unique_lock<std::mutex> lock(scheduler_mutex);if(scheduler_stats){lock_wait_ns+=std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now()-lock_started).count();}while(ready_cursor==ready.size()&&remaining!=0&&!build_cancel::requested()){scheduler_cv.wait_for(lock,std::chrono::milliseconds(20));if(scheduler_stats)++wakeups;}if(build_cancel::requested()||!remaining)break;index=ready[ready_cursor++];if(scheduler_stats){++active;peak_active=std::max(peak_active,active);}}
            else {index=next.fetch_add(1);if(index>=jobs.size()||build_cancel::requested())break;}
            if(has_build_dependencies&&blocked[index]){complete_job(index);continue;}
            if(jobs[index].validation_only) {
                if(prerequisite_executed[index]) {
                    auto reasons=build_reasons(*jobs[index].info, &worker_cache);
                    if(!reasons.empty()){executed[index]=1;expanded_jobs[index].reasons=std::move(reasons);}
                }
                if(!executed[index]){worker_cache.clear();succeeded[index]=1;complete_job(index);continue;}
            }
            // Worker-generated build errors are buffered per job index (each
            // worker owns its slots, so no shared buffer needs locking). They
            // are emitted only after progress has stopped, so no diagnostic
            // can ever be written into an active progress line.
            {
                std::optional<BuildError> build_error;
                succeeded[index] = build_one(*jobs[index].info, &build_error, discovered.empty()?nullptr:&discovered[index]) ? 1 : 0;
                if (build_error) errors[index] = std::make_unique<BuildError>(std::move(*build_error));
            }
            if (has_build_dependencies) worker_cache.clear();
            complete_job(index);
        }
    };

    std::atomic<unsigned long long> pack_shard_counter{0};
    std::atomic<std::size_t> finished_workers{0};
    std::mutex finished_mutex;
    std::condition_variable finished_cv;
    auto pack_worker = [&] {
        ActivePackShard shard;
        shard.project = this;
        shard.counter = &pack_shard_counter;
        tls_active_pack_shard = &shard;
        worker();
        tls_active_pack_shard = nullptr;
        shard.close();
        if (shard.wrote && !shard.path.empty()) {
            std::lock_guard<std::mutex> lock(pack_shards_mutex_);
            pack_shard_paths_.push_back(shard.path);
        }
        finished_workers.fetch_add(1, std::memory_order_release);
        finished_cv.notify_all();
    };
    std::vector<std::thread> workers;
    workers.reserve(thread_count);
    for (std::size_t i = 0; i < thread_count; ++i) workers.emplace_back(pack_worker);
    {
        long long grace_ms = 5000;
        if (const char* configured = std::getenv("NIFT_CANCEL_GRACE_MS"); configured && *configured) {
            char* end = nullptr;
            const long long parsed = std::strtoll(configured, &end, 10);
            if (end && *end == '\0' && parsed > 0) grace_ms = parsed;
        }
        std::unique_lock<std::mutex> lock(finished_mutex);
        bool cancel_deadline_started = false;
        auto cancel_deadline = std::chrono::steady_clock::time_point{};
        while (finished_workers.load(std::memory_order_acquire) < workers.size()) {
            if (build_cancel::requested()) {
                scheduler_cv.notify_all();
                const auto now = std::chrono::steady_clock::now();
                if (!cancel_deadline_started) {
                    cancel_deadline = now + std::chrono::milliseconds(grace_ms);
                    cancel_deadline_started = true;
                }
                if (now >= cancel_deadline) build_cancel::force_abort();
                finished_cv.wait_until(lock, std::min(cancel_deadline, now + std::chrono::milliseconds(50)));
            } else {
                finished_cv.wait_for(lock, std::chrono::milliseconds(50));
            }
        }
    }
    mem_stat("build_many:workers-started");
    for (auto& worker_thread : workers) worker_thread.join();
    mem_stat("build_many:workers-joined");
    if (const char* cache_stats = std::getenv("NIFT_CACHE_STATS"); cache_stats && *cache_stats && std::string(cache_stats) != "0") {
        std::size_t source_entries = 0, source_bytes = 0, status_entries = 0, hash_entries = 0;
        {
            std::lock_guard<std::mutex> lock(source_cache_mutex_);
            source_entries = shared_source_cache_.size();
            for (const auto& entry : shared_source_cache_) source_bytes += entry.second ? entry.second->size() : 0;
            status_entries = observed_source_statuses_.size();
            hash_entries = observed_source_hashes_.size();
        }
        std::size_t json_entries = 0;
        {
            std::lock_guard<std::mutex> lock(json_cache_mutex_);
            json_entries = shared_json_cache_.size() + shared_runtime_json_cache_.size();
        }
        std::fprintf(stderr, "NIFT_CACHE_STATS phase=workers-joined source_entries=%zu source_bytes=%zu status_entries=%zu hash_entries=%zu json_entries=%zu\n",
                     source_entries, source_bytes, status_entries, hash_entries, json_entries);
    }
    // Rendering caches (all unique source bytes, observed hashes/statuses, JSON
    // values and dependency hashes) are no longer needed once every worker has
    // joined. Release them before metadata consolidation so the peak of the
    // merge/finalisation phase does not retain the entire per-page read cache;
    // on million-page full builds this is hundreds of MiB (several GiB at
    // Smithsonian scale). Warnings/site records needed for the summary remain.
    {
        std::lock_guard<std::mutex> lock(source_cache_mutex_);
        shared_source_cache_.clear();
        observed_source_hashes_.clear();
        observed_source_statuses_.clear();
        retired_sources_.clear();
    }
    {
        std::lock_guard<std::mutex> lock(json_cache_mutex_);
        shared_json_cache_.clear();
        shared_runtime_json_cache_.clear();
    }
    {
        std::lock_guard<std::mutex> lock(hash_mutex_);
        current_hash_cache_.clear();
        refreshed_hashes_.clear();
    }
#if defined(__GLIBC__)
    // Return the released per-page read-cache pages to the OS before the
    // metadata merge allocates its consolidation tables; otherwise glibc keeps
    // the freed arenas resident and merge peak RSS includes both phases.
    ::malloc_trim(0);
#endif
    mem_stat("build_many:worker-caches-released");
    test_hold_cancelled();
    const bool cancelled = build_cancel::requested();
    const int cancel_code = build_cancel::exit_code();
    bool content_root_race = false;
    if (content_root_started_absent) {
        const fs::path content_root = (root / config.content_dir).lexically_normal();
        std::error_code race_ec;
        const auto race_status = fs::status(content_root, race_ec);
        const bool now_absent = !race_ec ? race_status.type() == fs::file_type::not_found
                                          : (race_ec == std::errc::no_such_file_or_directory || race_ec == std::errc::not_a_directory);
        if (!now_absent) {
            content_root_race = true;
            content_root_absent_ = false;
            content_root_prefix_.clear();
        }
    }
    bool pack_replace_all = !cancelled && !partial_tracked_ && jobs.size() >= tracked.size() && !jobs.empty();
    if (pack_replace_all) {
        for (std::size_t i = 0; i < jobs.size(); ++i)
            if (!succeeded[i] || jobs[i].validation_only) { pack_replace_all = false; break; }
    }
    bool metadata_committed = true;
    if (cancelled && !partial_tracked_ && authoritative_metadata_ && info_pack_enabled() &&
        !filesystem::path_exists(root / ".nift/public/page-cache.bin")) {
        // An initial authoritative build has no base page-cache to append a
        // partial delta to. Commit completed records plus complex placeholders
        // for pending pages; the next build treats exactly those as pending.
        metadata_committed = merge_pack_shards(true, true);
    } else {
        // During cancellation and while a recovery fold is pending, append the
        // validated records in place without building a large compaction map;
        // the fold rewrites the base cache and removes the overlay next.
        metadata_committed = merge_pack_shards(pack_replace_all, false, cancelled || defer_delta_compaction);
    }
    const bool metadata_commit_failed = authoritative_metadata_ && !metadata_committed;
    mem_stat("build_many:after-merge-pack-shards");
    if (metadata_commit_failed) mark_unresolved();
    if (cancelled && authoritative_metadata_ && info_pack_enabled()) {
        // Mark the authoritative epoch as interrupted. The next successful
        // build folds completed delta records back into the base cache once
        // pending work is empty; unlike a stale sidecar, this marker is only
        // written by cancellation and never by an ordinary mixed/missing
        // targeted command.
        (void)filesystem::write_file(root / ".nift/public/authoritative-metadata",
                                     "NIFT authoritative metadata pending\n");
    }
    std::vector<std::string> snapshot_parents;
    bool snapshot_refresh_all = false;
    bool snapshot_should_refresh = false;
    if (info_pack_enabled() && dir_snapshot_loaded_) {
        std::unordered_set<std::string> parents;
        for (std::size_t i = 0; i < jobs.size(); ++i)
            if (succeeded[i] && (!has_build_dependencies || executed[i])) collect_dir_parents(*jobs[i].info, parents);
        {
            std::lock_guard<std::mutex> lock(dir_snapshot_mismatch_mutex_);
            for (const auto& parent : dir_snapshot_mismatch_parents_) parents.insert(parent);
            dir_snapshot_mismatch_parents_.clear();
        }
        if (!parents.empty()) snapshot_should_refresh = true;
        snapshot_parents.assign(parents.begin(), parents.end());
    }

    // D-020: record the outcome in the failed-page list. Succeeded pages leave
    // it; failed pages join it; a page blocked by a failed prerequisite never
    // ran and joins it too (it must be rebuilt once the prerequisite is fixed,
    // even when it was selected by --all or --repair). Validation-only jobs
    // were clean and are re-validated next time, so they are left alone.
    {
        bool changed = failed_pages_dirty_ || !failed_now_.empty() || content_root_race || cancelled;
        std::unordered_set<std::string> succeeded_names, failed_names(failed_now_), pending_names;
        for (std::size_t i = 0; i < jobs.size(); ++i) {
            const std::string& name = jobs[i].info->name;
            if (succeeded[i] && (!has_build_dependencies || executed[i])) {
                if (failed_pages_.count(name) || pending_pages_.count(name)) changed = true;
                succeeded_names.insert(name);
                if (content_root_race) failed_names.insert(name);
            } else if (has_build_dependencies && blocked[i] && !jobs[i].validation_only) {
                failed_names.insert(name);
                changed = true;
            } else if (cancelled && record_unfinished_pending && !jobs[i].validation_only) {
                pending_names.insert(name);
            }
        }
        failed_now_.clear();
        if (changed) {
            if (!save_failed_pages(succeeded_names, failed_names, pending_names)) {
                mark_unresolved();
                std::lock_guard<std::mutex> lock(console::output_mutex);
                std::cerr << console::error_label() << " could not record failed pages in "
                          << relative(failed_pages_path()) << '\n';
            }
            test_crash_point("failed-list");
        }
    }
    last_build_settled_ = !cancelled;

    // Deterministic shutdown: stop the renderer, join it, erase the transient
    // line and flush — only then may diagnostics and the summary be written.
    progress.finish();
    if(!discovered.empty()&&niftid::publish(root,identity_catalogue_.get(),discovered))identity_reload_pending_=true;
    if(scheduler_stats)std::cerr<<"BUILD_DAG nodes="<<pending.size()<<" edges="<<edge_count<<" peak_ready="<<peak_ready<<" peak_active="<<peak_active<<" blocked="<<blocked_count<<" wakeups="<<wakeups<<" lock_wait_ns="<<lock_wait_ns<<" plan_ns="<<planning_ns<<'\n';

    if(scheduler_stats&&!queue_samples.empty()) {
        std::cerr<<"BUILD_DAG_QUEUE";
        for(const auto& sample:queue_samples)std::cerr<<' '<<sample.completed<<':'<<sample.ready<<':'<<sample.active<<':'<<sample.elapsed_ns;
        std::cerr<<'\n';
    }

    last_build_affected.clear();
    for (std::size_t i = 0; i < jobs.size(); ++i)
        if (succeeded[i] && (!has_build_dependencies||executed[i])) last_build_affected.push_back(jobs[i].info->name);

    {
        std::map<std::string, std::vector<BuildWarning>> warnings;
        { std::lock_guard<std::mutex> lock(site_warning_mutex_); warnings.swap(site_warnings_by_page_); }
        // A warning in a shared template or partial is reported once per
        // build, not once per page that includes it.
        std::vector<BuildWarning> unique;
        std::map<std::string, std::size_t> index;
        for (std::size_t i = 0; i < jobs.size(); ++i) {
            const auto found = warnings.find(jobs[i].info->name);
            if (found == warnings.end()) continue;
            for (const auto& warning : found->second) {
                const std::string key = warning.kind + '\x1f' + warning.source_file.generic_string() + '\x1f' +
                    std::to_string(warning.line) + ':' + std::to_string(warning.column) + '\x1f' + warning.message;
                const auto inserted = index.emplace(key, unique.size());
                if (inserted.second) unique.push_back(warning);
            }
        }
        for (const auto& warning : unique) print_build_warning(warning);
        // Review R1: warnings recorded at earlier builds of pages that were
        // not rebuilt now are summarised (nift status lists them).
        std::set<std::string> rebuilt;
        for (const auto& job : jobs) rebuilt.insert(job.info->name);
        print_outstanding_warning_summary(rebuilt);
    }
    for (std::size_t i = 0; i < jobs.size(); ++i)
        if (errors[i]) print_build_error(*errors[i]);

    std::size_t successful_count = 0;
    std::size_t validated_count=0;
    for(std::size_t i=0;i<jobs.size();++i)if(succeeded[i]){if(has_build_dependencies&&!executed[i])++validated_count;else ++successful_count;}
    const std::size_t missing_requested = targeted && requested_count > initial_jobs.size() ? requested_count - initial_jobs.size() : 0;
    const std::size_t failed_count = jobs.size() - successful_count - validated_count + missing_requested;

    std::lock_guard<std::mutex> lock(console::output_mutex);

    bool has_rebuild_reasons = false;
    for (const auto& job : jobs) {
        if (!job.reasons.empty()) { has_rebuild_reasons = true; break; }
    }

    const bool detailed = full_detail || (has_rebuild_reasons && jobs.size() <= detailed_build_output_limit);
    if (!console::build_quiet() && cancelled) {
        const std::size_t completed_pages = successful_count;
        const std::size_t remaining_pages = jobs.size() - successful_count - validated_count + missing_requested;
        std::cout << console::warning_label() << " Cancelling build safely...\n\n";
        std::cout << completed_pages << " page" << (completed_pages == 1 ? "" : "s") << " completed.\n";
        std::cout << remaining_pages << " page" << (remaining_pages == 1 ? "" : "s") << " remaining.\n\n";
        std::cout << console::good("Build state saved successfully.") << '\n';
        std::cout << "Run " << console::good("nift build") << " to continue.\n";
    } else if (!console::build_quiet()) {
    if (detailed) {
        for (std::size_t i = 0; i < jobs.size(); ++i) {
            if (!succeeded[i] || (has_build_dependencies&&!executed[i])) continue;
            std::cout << console::good("built") << ' ' << console::path(jobs[i].info->name) << '\n';
            for (const auto& reason : jobs[i].reasons)
                std::cout << console::dim("    ↳ " + reason) << '\n';
        }
    } else if (has_rebuild_reasons) {
        std::map<std::string, std::size_t> reason_counts;
        for (std::size_t i = 0; i < jobs.size(); ++i) {
            if (!succeeded[i] || (has_build_dependencies&&!executed[i])) continue;
            for (const auto& reason : jobs[i].reasons) ++reason_counts[reason];
        }

        if (!reason_counts.empty()) {
            std::cout << console::dim("rebuild causes:") << '\n';
            for (const auto& [reason, count] : reason_counts)
                std::cout << "  " << console::dim("↳ " + reason + " → " + std::to_string(count) + (count == 1 ? " file" : " files")) << '\n';
        }

        std::cout << console::dim("affected files: ");
        std::size_t shown = 0;
        for (std::size_t i = 0; i < jobs.size() && shown < summary_path_sample_limit; ++i) {
            if (!succeeded[i] || (has_build_dependencies&&!executed[i])) continue;
            if (shown) std::cout << console::dim(", ");
            std::cout << console::path(jobs[i].info->name);
            ++shown;
        }
        if (successful_count > shown) std::cout << console::dim("  +" + std::to_string(successful_count - shown) + " more");
        std::cout << '\n';
    }

    if(!successful_count&&!failed_count&&!targeted) {
        std::cout<<console::good("✓")<<' '<<requested_count<<" tracked files are up to date\n";
    } else if(targeted&&has_build_dependencies) {
        std::cout<<successful_count<<" target/prerequisite items built; "<<validated_count<<" prerequisites up to date"<<(failed_count?"; build failed":"; build succeeded")<<'\n';
    } else if (targeted) {
        // Keep the historical wording because scripts and the regression suite rely on it.
        if (failed_count == 0) std::cout << console::good("📦") << " all " << successful_count << " specified files built successfully\n";
        else std::cout << successful_count << " of " << requested_count << " specified files built successfully\n";
    } else if (failed_count == 0) {
        const bool incremental = !jobs.empty() && !jobs.front().reasons.empty();
        std::cout << console::good("📦") << ' ' << successful_count << ' '
                  << (successful_count == 1 ? "file " : "files ")
                  << (incremental ? "rebuilt" : "built") << " successfully\n";
    } else {
        std::cout << successful_count << " of " << jobs.size() << " files built successfully\n";
    }
    }

    if (content_root_race || metadata_commit_failed) {
        if (content_root_race)
            std::cerr << console::error_label() << " optional content appeared during the build; affected pages were marked for rebuild\n";
        if (metadata_commit_failed)
            std::cerr << console::error_label() << " failed to commit consolidated page metadata\n";
    }
    if (snapshot_should_refresh && failed_count == 0 && !content_root_race && !metadata_commit_failed && !cancelled)
        refresh_dir_snapshot(snapshot_refresh_all, snapshot_parents);
    mem_stat("build_many:done");
    if (cancelled) return cancel_code;
    return failed_count == 0 && !content_root_race && !metadata_commit_failed ? 0 : 1;
}

namespace {
// D-020: a stale marker is evidence that a previous epoch died mid-mutation
// (crash, SIGKILL, power loss). Its recovery is the repair epoch, whose
// convergence to a clean-build-equivalent state is the tested repair contract,
// so it runs automatically - loudly - instead of locking the project.
void announce_automatic_recovery() {
    std::lock_guard<std::mutex> lock(console::output_mutex);
    std::cerr << console::warning_label() << " unfinished build detected: a previous build was interrupted before it finished.\n";
    std::cerr << "  Recovering automatically: rebuilding every page and removing stale derived files"
              << " (the same as " << console::good("nift build --repair") << ").\n";
}

bool refuse_ownership(ProjectOwnership::State state, const std::string& marker) {
    if (state == ProjectOwnership::State::Live) {
        std::lock_guard<std::mutex> lock(console::output_mutex);
        std::cerr << console::error_label() << " another build appears to be running;"
                  << " refusing to mutate build state\n";
        return true;
    }
    if (state == ProjectOwnership::State::Failed) {
        std::lock_guard<std::mutex> lock(console::output_mutex);
        std::cerr << console::error_label() << " could not acquire the build lock ("
                  << marker << ")\n";
        return true;
    }
    return false;
}
} // namespace

int ProjectInfo::build_all(bool force, bool explain, bool repair) {
    filesystem::begin_recovery_epoch();

    // Acquire live-build ownership (OS lock + durable .unfinished marker)
    // BEFORE the first derived-state mutation. The first mutation in the build
    // path is reconcile_watch() (it removes outputs for disappeared watched
    // pages and rewrites watched state). Load/validation happened in open().
    //
    // A live owner is refused. A stale marker (previous epoch interrupted) is
    // taken over: build --repair does so explicitly, and every other build
    // recovers automatically by running the same repair epoch (D-020). No
    // derived state is mutated before acquisition, and nothing is mutated
    // after the marker is removed.
    ProjectOwnership ownership(root / ".nift/.unfinished");
    const ProjectOwnership::State ownership_state = ownership.acquire();
    if (refuse_ownership(ownership_state, relative(root / ".nift/.unfinished"))) return 1;
    if (ownership_state == ProjectOwnership::State::Stale && !repair) {
        announce_automatic_recovery();
        force = true;
        repair = true;
    }
    return build_all_owned(ownership, force, explain, repair);
}

int ProjectInfo::build_all_owned(ProjectOwnership& ownership, bool force, bool explain, bool repair) {
    auto early_cancel = [&]() -> int {
        if (!build_cancel::requested()) return -1;
        if (repair) mark_unresolved();
        return finish_if_epoch_complete(ownership, build_cancel::exit_code(), repair);
    };
    if (build_cancel::requested()) return early_cancel();
    if (partial_tracked_ && !authoritative_fast_loaded_ && !ensure_full_tracked_loaded()) {
        return finish_if_epoch_complete(ownership, 1, repair);
    }
    if (authoritative_fast_loaded_ && (force || repair)) {
        if (!ensure_full_tracked_loaded()) return finish_if_epoch_complete(ownership, 1, repair);
    }
    if (build_cancel::requested()) return early_cancel();
    const bool initial_large_authoritative = info_pack_enabled() && fresh_metadata_ &&
        !filesystem::path_exists(root / ".nift/public/page-cache.bin");
    retire_authoritative_metadata_if_disabled();
    if (info_pack_enabled() && !config.strict_values) {
        bool cleanup_required = converted_authoritative_;
        if (!authoritative_metadata_ && (force || repair || fresh_metadata_)) {
            authoritative_metadata_ = true;
            cleanup_required = !fresh_metadata_;
        }
        if (authoritative_metadata_) {
            if (!activate_authoritative_metadata(cleanup_required)) {
                ownership.finish();
                std::lock_guard<std::mutex> lock(console::output_mutex);
                std::cerr << console::error_label() << " could not initialise authoritative page metadata\n";
                return 1;
            }
            if (cleanup_required) converted_authoritative_ = true;
        }
    }
    if (build_cancel::requested()) return early_cancel();
    flush_pending_sidecar_cache();
    mem_stat("build:after-activate");
    mutation_started_.store(false, std::memory_order_relaxed);
    unresolved_mutation_.store(false, std::memory_order_relaxed);
    last_build_settled_ = false;
    test_crash_point("acquired");

    // reconcile_watch is idempotent and its mutations are complete when it
    // returns true. A failure after it removed files is the one reconcile case
    // that stays unresolved (the marker is kept; the next build recovers).
    if (!reconcile_watch()) {
        if (mutation_started()) mark_unresolved();
        return finish_if_epoch_complete(ownership, 1, repair);
    }
    test_crash_point("reconciled");
    if (build_cancel::requested()) return early_cancel();
    reset_build_caches();
    // The failed list on disk is authoritative inside the epoch (another
    // process may have changed it since this ProjectInfo was opened).
    load_failed_pages();
    if (!prune_failed_pages()) mark_unresolved();
    if (build_cancel::requested()) return early_cancel();
    const bool had_pending_before = !pending_pages_.empty();
    bool marker_pending = false;
    if (const auto marker_contents = filesystem::read_file_checked(root / ".nift/public/authoritative-metadata")) {
        marker_pending = *marker_contents != "NIFT authoritative metadata v1\n";
    }
    const std::string mode = nift_hooks::effective_mode(force, repair, build_mode_hint_);
    // Project pre-hooks run before the affected-set calculation so generated
    // inputs can change dependencies for this invocation.
    { std::string hook_error;
      if (!nift_hooks::run_project_hooks(root, config, "pre", mode, hook_error)) {
          if (build_cancel::requested()) return early_cancel();
          std::lock_guard<std::mutex> lock(console::output_mutex);
          std::cerr << console::error_label() << ' ' << hook_error << '\n';
          return finish_if_epoch_complete(ownership, 1, repair);
      }
    }
    if (build_cancel::requested()) return early_cancel();
    test_crash_point("pre-hooks");
    current_hook_mode_ = mode;

    bool fast_jobs_clean = false;
    if (authoritative_fast_loaded_) {
        if (!force && !repair && authoritative_fast_validate()) {
            fast_jobs_clean = true;
        } else if (!ensure_full_tracked_loaded()) {
            return finish_if_epoch_complete(ownership, 1, repair);
        }
    }

    std::vector<BuildJob> jobs;
    if (fast_jobs_clean) {
        // The fast validator proved every authoritative page clean without
        // materialising the tracked registry. build_many() with no jobs emits
        // the ordinary up-to-date summary and finalises dir snapshots.
    } else {
    jobs.reserve(tracked.size());
    if (force || tracked.size() < 2) {
        for (std::size_t index = 0; index < tracked.size(); ++index) {
            if ((index & 4095u) == 0 && build_cancel::requested()) return early_cancel();
            auto& info = tracked[index];
            if (force) jobs.push_back({&info, {}});
            else {
                auto reasons = build_reasons(info, nullptr, true);
                if (!reasons.empty()) jobs.push_back({&info, std::move(reasons)});
            }
        }
    } else {
        const unsigned hardware = std::max(1u, std::thread::hardware_concurrency());
        std::size_t thread_count = config.build_threads < 0 ? static_cast<std::size_t>(-static_cast<long long>(config.build_threads)) * hardware : (config.build_threads == 0 ? hardware : static_cast<std::size_t>(config.build_threads));
        thread_count = std::max<std::size_t>(1, std::min(thread_count, tracked.size()));

        std::vector<std::vector<std::string>> reasons(tracked.size());
        std::vector<std::thread> workers;
        workers.reserve(thread_count);
        for (std::size_t t = 0; t < thread_count; ++t) {
            const std::size_t begin = (tracked.size() * t) / thread_count;
            const std::size_t end = (tracked.size() * (t + 1)) / thread_count;
            workers.emplace_back([&, begin, end] {
                DependencyStatusCache cache;
                for (std::size_t index = begin; index < end; ++index) {
                    if (build_cancel::requested()) break;
                    reasons[index] = build_reasons(tracked[index], &cache, true);
                    if (tracked.size() >= (1u << 15) && ((index - begin + 1) & 4095u) == 0)
                        release_pack_record_range(index + 1 - 4096, 4096);
                }
            });
        }
        for (auto& worker : workers) worker.join();
        for (std::size_t i = 0; i < tracked.size(); ++i)
            if (!reasons[i].empty()) jobs.push_back({&tracked[i], std::move(reasons[i])});
    }
    }

    if (build_cancel::requested()) return early_cancel();
    test_cancel_pause("before-pages");
    if (build_cancel::requested()) return early_cancel();
    const bool record_pending = !repair && ((force && !initial_large_authoritative));
    mem_stat("build:jobs-ready");
    int result = build_many(jobs, false, explain, fast_jobs_clean ? total_tracked_count_ : tracked.size(), record_pending,
                            had_pending_before || marker_pending);
    mem_stat("build:after-build-many");
    test_crash_point("pages-done");
    if (build_cancel::requested()) {
        if (repair) mark_unresolved();
        return finish_if_epoch_complete(ownership, build_cancel::exit_code(), repair);
    }
    test_cancel_pause("before-post-hooks");
    if (build_cancel::requested()) {
        if (repair) mark_unresolved();
        return finish_if_epoch_complete(ownership, build_cancel::exit_code(), repair);
    }
    if (result == 0) {
        std::string hook_error;
        if (!nift_hooks::run_project_hooks(root, config, "post", mode, hook_error)) {
            if (build_cancel::requested()) {
                if (repair) mark_unresolved();
                return finish_if_epoch_complete(ownership, build_cancel::exit_code(), repair);
            }
            std::lock_guard<std::mutex> lock(console::output_mutex);
            std::cerr << console::error_label() << ' ' << hook_error << '\n';
            result = 1;
        }
    }
    if (result == 0 && build_cancel::requested()) {
        if (repair) mark_unresolved();
        return finish_if_epoch_complete(ownership, build_cancel::exit_code(), repair);
    }
    test_cancel_pause("before-finalize");
    if (result == 0 && build_cancel::requested()) {
        if (repair) mark_unresolved();
        return finish_if_epoch_complete(ownership, build_cancel::exit_code(), repair);
    }
    mem_stat("build:before-finalize");
    if (result == 0 && authoritative_metadata_ && (had_pending_before || marker_pending) &&
        pending_pages_.empty() && filesystem::path_exists(pack_delta_path(root))) {
        if (!fold_authoritative_delta()) {
            std::lock_guard<std::mutex> lock(console::output_mutex);
            std::cerr << console::warning_label() << " recovered page metadata was kept as a delta overlay; a later full build will fold it\n";
        }
    }
    if (result == 0 && authoritative_metadata_) {
        ensure_info_pack_loaded();
        if (!compact_cache_ || !compact_cache_->authoritative) {
            result = 1;
            mark_unresolved();
            std::lock_guard<std::mutex> lock(console::output_mutex);
            std::cerr << console::error_label() << " consolidated page metadata was not committed\n";
        } else {
            if (converted_authoritative_ || force || repair) remove_obsolete_info_files();
            if (!finalize_authoritative_metadata()) {
                result = 1;
                mark_unresolved();
                std::lock_guard<std::mutex> lock(console::output_mutex);
                std::cerr << console::error_label() << " could not finalise authoritative page metadata\n";
            } else if (build_cancel::requested()) {
                if (repair) mark_unresolved();
                return finish_if_epoch_complete(ownership, build_cancel::exit_code(), repair);
            }
        }
    } else if (build_cancel::requested()) {
        if (repair) mark_unresolved();
        return finish_if_epoch_complete(ownership, build_cancel::exit_code(), repair);
    }
    mem_stat("build:after-finalize");
    test_crash_point("post-hooks");
    return finish_if_epoch_complete(ownership, result, repair);
}

int ProjectInfo::finish_if_epoch_complete(ProjectOwnership& ownership, int result, bool repair) {
    struct HybridStatsPrinter { const ProjectInfo* project; ~HybridStatsPrinter() { project->print_hybrid_stats(); } } hybrid_stats_printer{this};
    // D-020: the marker records uncertainty, not failure. An ordinary failure
    // leaves every page consistent (succeeded pages committed; failed and
    // blocked pages carry failure records and keep their last-good outputs),
    // so it ends cleanly with a non-zero status and the marker removed. A
    // repair (explicit or automatic) clears pre-existing crash evidence only
    // when every page was settled by this epoch and the required sweep
    // converged; failed pages then carry failure records, so the next build
    // rebuilds them normally. Ownership is released either way.
    if (repair && !unresolved_mutation()) {
        if (!last_build_settled_) {
            mark_unresolved(); // pages were not rebuilt: crash evidence stands
        } else {
            test_crash_point("repair-sweep");
            if (!repair_derived_state()) {
                mark_unresolved();
                std::lock_guard<std::mutex> lock(console::output_mutex);
                std::cerr << console::error_label() << " repair could not remove stale derived files\n";
                result = result ? result : 1;
            }
        }
    }
    if (unresolved_mutation()) {
        std::lock_guard<std::mutex> lock(console::output_mutex);
        if (repair && build_cancel::requested()) {
            std::cerr << console::warning_label() << " build cancelled during recovery; kept .nift/.unfinished,"
                      << " so the next " << console::good("nift build")
                      << " recovers automatically\n";
        } else {
            std::cerr << console::error_label() << " build state could not be confirmed consistent after the errors above;"
                      << " kept .nift/.unfinished, so the next " << console::good("nift build")
                      << " recovers automatically once they are fixed\n";
        }
        return result ? result : 1;
    }
    ownership.finish(); // remove marker strictly after the final mutation
    return result;
}

namespace {
// Parses a decimal pagination-page suffix beginning at `begin` in `s`. Returns
// true and sets `page` (>= 2) only when the suffix matches Nift's canonical
// pagination grammar: entirely decimal digits, NO leading zero (Nift emits
// unpadded std::to_string(page), so "-02"/"-003" are paths Nift never
// generates), numerically >= 2, and representable without overflow. Everything
// else - non-digits, leading zeros ("-0", "-00", "-01", "-02", "-0009"),
// values below 2, oversized/overflowing values - returns false so callers
// PRESERVE the file.
bool parse_pagination_index(const std::string& s, std::size_t begin, std::size_t& page) {
    if (begin >= s.size()) return false;
    if (s[begin] == '0') return false; // non-canonical leading zero
    std::uint64_t value = 0;
    for (std::size_t i = begin; i < s.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        if (c < '0' || c > '9') return false;
        const std::uint64_t digit = static_cast<std::uint64_t>(c - '0');
        if (value > (std::numeric_limits<std::uint64_t>::max() - digit) / 10) return false;
        value = value * 10 + digit;
    }
    if (value < 2 || value > static_cast<std::uint64_t>(std::numeric_limits<std::size_t>::max()))
        return false;
    page = static_cast<std::size_t>(value);
    return true;
}
} // namespace

bool ProjectInfo::repair_derived_state() {
    // Ownership model (CP4-DESIGN.md): only files Nift can establish as its
    // own derived artifacts are removed. The output tree is never wiped, and
    // derived metadata is never used to authorize deleting a public file.
    // Current info paths identify the page (the info filename derives from the
    // OUTPUT path, not the page name - the "/" page's info is index.info.json).
    std::unordered_set<fs::path> current_info_paths;
    current_info_paths.reserve(tracked.size());
    std::unordered_set<fs::path> current_owned;
    struct PaginationPattern { std::string base; std::string ext; };
    std::unordered_map<std::string, std::vector<PaginationPattern>> patterns_by_dir;

    for (const auto& info : tracked) {
        current_info_paths.insert(info_path(info).lexically_normal());
        const fs::path out = output_path(info).lexically_normal();
        current_owned.insert(out);
        // Current pagination count from the just-written .info.json (the
        // rebuild succeeded, so every page's info is fresh and valid).
        std::size_t pages = 0;
        json::Document doc;
        std::string error;
        if (load_json_file(info_path(info), doc, error) && doc.is_object() &&
            doc.has("pagination-pages") && doc["pagination-pages"].is_number() &&
            std::isfinite(doc["pagination-pages"].num) && doc["pagination-pages"].num >= 1)
            pages = static_cast<std::size_t>(doc["pagination-pages"].num);
        for (std::size_t n = 2; n <= pages; ++n)
            current_owned.insert(pagination_output_path(info, n).lexically_normal());
        // Every currently paginated page's namespace is registered, also when
        // it now has a single page (D-020: surplus left by an interrupted
        // attempt is removed whatever the last count was).
        if (pages >= 2 || info.paginate_value().has_value()) {
            // Register the in-use pagination namespace so the output-tree
            // sweep can remove surplus pages N > count (ownership established
            // by the current render).
            const std::string ext = info.output_ext_value().empty() ? config.output_ext : info.output_ext_value();
            patterns_by_dir[out.parent_path().generic_string()].push_back(
                {out.stem().generic_string(), ext});
        }
    }

    // 1. Pagination surplus sweep (REQUIRED): files in a currently-paginated
    //    tracked page's <base>-<N> namespace beyond the current count. A
    //    traversal error or a failed removal means repair has not converged.
    {
        std::error_code ec;
        const fs::path output_root = root / config.output_dir;
        if (fs::is_directory(output_root, ec)) {
            for (const auto& entry : fs::recursive_directory_iterator(output_root, ec)) {
                if (ec) return false; // incomplete traversal: do not certify success
                std::error_code fec;
                if (!entry.is_regular_file(fec) || fec) continue;
                const fs::path path = entry.path().lexically_normal();
                if (current_owned.count(path)) continue;
                const auto it = patterns_by_dir.find(path.parent_path().generic_string());
                if (it == patterns_by_dir.end()) continue;
                const std::string fname = path.stem().generic_string();
                const std::string ext = path.extension().generic_string();
                for (const auto& pattern : it->second) {
                    if (ext != pattern.ext) continue;
                    const std::size_t marker = pattern.base.size();
                    if (fname.size() < marker + 2 || fname.compare(0, marker, pattern.base) != 0 ||
                        fname[marker] != '-')
                        continue;
                    // The suffix must be entirely decimal digits and parse to a
                    // numeric index N >= 2 (Nift pagination starts at -2, so
                    // -0 and -1 are NOT in the owned namespace). Leading zeros
                    // that numerically fall below 2, and oversized/overflowing
                    // suffixes, fail closed (preserve the file).
                    std::size_t page_index = 0;
                    if (parse_pagination_index(fname, marker + 1, page_index)) {
                        if (!filesystem::remove_owned_file(path)) return false;
                    }
                    break; // this file belongs to this page's namespace (kept or removed)
                }
            }
        }
    }

    // 2. Orphan .info.json sweep (REQUIRED): every .info.json under
    //    .nift/public/ is Nift-owned derived metadata, so an orphan's metadata
    //    is deleted. Its historical public output is PRESERVED: the only way
    //    to know that output's path/extension is the derived metadata itself,
    //    which repair must distrust (a corrupt-but-valid info could name any
    //    path, and a custom historical output extension makes a default-ext
    //    guess unsafe). This is the documented orphan-output limitation.
    {
        std::error_code ec;
        const fs::path info_root = root / ".nift" / config.output_dir;
        if (fs::is_directory(info_root, ec)) {
            for (const auto& entry : fs::recursive_directory_iterator(info_root, ec)) {
                if (ec) return false; // incomplete traversal
                std::error_code fec;
                if (!entry.is_regular_file(fec) || fec) continue;
                const fs::path path = entry.path();
                const std::string filename = path.filename().generic_string();
                constexpr const char* suffix = ".info.json";
                if (filename.size() <= std::char_traits<char>::length(suffix) ||
                    filename.compare(filename.size() - std::char_traits<char>::length(suffix),
                                     std::char_traits<char>::length(suffix), suffix) != 0)
                    continue;
                if (current_info_paths.count(path.lexically_normal())) continue; // current page
                // Nift writes .info.json read-only; Windows cannot unlink a
                // read-only file unless the attribute is cleared first, so use
                // the ownership-aware removal (POSIX unlink also works from a
                // writable directory). Without this, repair failed on Windows
                // with ERROR_ACCESS_DENIED for an orphaned page's metadata.
                if (!filesystem::remove_owned_file(path)) return false; // required metadata removal failed
            }
        }
    }

    // 3. Stale stored-hash sweep (BEST-EFFORT cache hygiene): stored hashes
    //    are regenerable and invalidated independently (stored_hash_changed
    //    treats a missing hash as changed), so a failure here does not fail
    //    repair. Removes hashes whose mirrored SOURCE path no longer exists
    //    (the .hash suffix is stripped before mirroring).
    {
        std::error_code ec;
        const fs::path nift_root = root / ".nift";
        for (const auto& entry : fs::recursive_directory_iterator(nift_root, ec)) {
            if (ec) break; // best-effort
            std::error_code fec;
            if (!entry.is_regular_file(fec) || fec) continue;
            const fs::path path = entry.path();
            if (path.extension() != ".hash") continue;
            const fs::path rel = path.lexically_relative(nift_root);
            if (rel.empty()) continue;
            const std::string first = rel.begin()->generic_string();
            if (first == "public" || first == ".watch" || first == "config.json" || first == "tracked.json")
                continue;
            fs::path mirrored = root / rel;
            mirrored.replace_extension(); // strip the trailing .hash
            std::error_code mec;
            if (!fs::is_regular_file(mirrored, mec))
                std::filesystem::remove(path, mec);
        }
    }

    return true;
}

int ProjectInfo::build_names(const std::vector<std::string>& names, bool, bool explain) {
    filesystem::begin_recovery_epoch();

    // Only validation that is genuinely independent of the CURRENT reconciled
    // tracking state runs before acquisition: duplicate-string rejection reads
    // nothing from `tracked`. Tracked-name resolution must NOT happen here:
    // reconcile_watch() can structurally modify `tracked` (add discovered
    // pages, erase disappeared ones), which would invalidate any TrackedInfo*
    // captured across it.
    std::unordered_set<std::string> seen_names;
    for (const auto& name : names) {
        if (!seen_names.insert(name).second) {
            console::error("duplicate tracked name requested for build: '" + name + "'");
            return 1;
        }
    }

    // Targeted builds are derived-state mutators and take the same ownership:
    // refuse on a live owner. A stale marker is recovered automatically by the
    // project-wide repair epoch, which rebuilds the requested pages too (D-020).
    ProjectOwnership ownership(root / ".nift/.unfinished");
    const ProjectOwnership::State ownership_state = ownership.acquire();
    if (refuse_ownership(ownership_state, relative(root / ".nift/.unfinished"))) return 1;
    if (ownership_state == ProjectOwnership::State::Stale) {
        announce_automatic_recovery();
        return build_all_owned(ownership, /*force=*/true, explain, /*repair=*/true);
    }
    if (build_cancel::requested()) {
        ownership.finish();
        return build_cancel::exit_code();
    }

    retire_authoritative_metadata_if_disabled();
    flush_pending_sidecar_cache();
    mutation_started_.store(false, std::memory_order_relaxed);
    unresolved_mutation_.store(false, std::memory_order_relaxed);
    test_crash_point("acquired");

    if (!reconcile_watch()) {
        if (mutation_started()) mark_unresolved();
        return finish_if_epoch_complete(ownership, 1, /*repair=*/false);
    }
    test_crash_point("reconciled");
    if (build_cancel::requested()) return finish_if_epoch_complete(ownership, build_cancel::exit_code(), false);
    reset_build_caches();
    load_failed_pages();
    if (!prune_failed_pages()) mark_unresolved();
    if (build_cancel::requested()) return finish_if_epoch_complete(ownership, build_cancel::exit_code(), false);

    // CP3.2 lifetime invariant: TrackedInfo* jobs are obtained ONLY after the
    // last operation that can structurally modify `tracked` for this pass
    // (reconcile_watch above). This is what makes the pointers valid for
    // build_many, and it also preserves the pre-CP3 semantic that watch
    // reconciliation runs before targeted-name resolution (so a newly
    // discovered watched page can be targeted, and a disappeared one is
    // reported rather than dereferenced).
    std::vector<BuildJob> jobs;
    for (const auto& name : names) {
        if (TrackedInfo* info = find(name)) jobs.push_back({info, {}});
        else {
            std::lock_guard<std::mutex> lock(console::output_mutex);
            std::cout << "not tracking:\n " << name << '\n';
        }
    }
    if (jobs.empty()) {
        // Controlled failure: reconcile (if it removed anything) completed.
        return finish_if_epoch_complete(ownership, 1, /*repair=*/false);
    }

    const std::string mode = "names";
    { std::string hook_error;
      if (!nift_hooks::run_project_hooks(root, config, "pre", mode, hook_error)) {
          if (build_cancel::requested())
              return finish_if_epoch_complete(ownership, build_cancel::exit_code(), false);
          std::lock_guard<std::mutex> lock(console::output_mutex);
          std::cerr << console::error_label() << ' ' << hook_error << '\n';
          return finish_if_epoch_complete(ownership, 1, /*repair=*/false);
      }
    }
    if (build_cancel::requested())
        return finish_if_epoch_complete(ownership, build_cancel::exit_code(), false);
    test_crash_point("pre-hooks");
    current_hook_mode_ = mode;

    const int result = build_many(jobs, true, explain, names.size(), true);
    test_crash_point("pages-done");
    if (build_cancel::requested())
        return finish_if_epoch_complete(ownership, build_cancel::exit_code(), false);
    if (result == 0) {
        std::string hook_error;
        if (!nift_hooks::run_project_hooks(root, config, "post", mode, hook_error)) {
            if (build_cancel::requested())
                return finish_if_epoch_complete(ownership, build_cancel::exit_code(), false);
            std::lock_guard<std::mutex> lock(console::output_mutex);
            std::cerr << console::error_label() << ' ' << hook_error << '\n';
            return finish_if_epoch_complete(ownership, 1, /*repair=*/false);
        }
        if (build_cancel::requested())
            return finish_if_epoch_complete(ownership, build_cancel::exit_code(), false);
        if (authoritative_metadata_ && partial_tracked_) {
            (void)write_authoritative_fast_sidecar();
        }
    }
    if (const char* stats = std::getenv("NIFT_TARGETED_STATS"); stats && *stats && std::string(stats) != "0") {
        std::fprintf(stderr, "NIFT_TARGETED_STATS targeted=1 success=%d partial=%d materialized=%zu total=%zu pack_materialized=%d\n",
                     result == 0 ? 1 : 0, partial_tracked_ ? 1 : 0, tracked.size(), total_tracked_count_,
                     compact_cache_ ? 1 : 0);
    }
    test_crash_point("post-hooks");
    return finish_if_epoch_complete(ownership, result, /*repair=*/false);
}

bool ProjectInfo::reconcile_watch() { return watch_->reconcile(*this); }
