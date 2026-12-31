#pragma once
#include "TaskCache.h"

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <mutex>
#include <set>
#include <string>

namespace nift::tasks {

struct RemoteCacheSettings {
    bool configured = false;
    std::string base_url;
    std::string namespace_id;
    std::string token_env = "NIFT_TASK_CACHE_TOKEN";
    std::string ca_path;
    std::string signing_key_env;
    bool sign_required = false;
    bool strict = false;
    int timeout_seconds = 15;
    int retries = 2;
    bool read_enabled = false;
    bool write_enabled = false;
};

class RemoteCacheClient {
public:
    RemoteCacheClient(RemoteCacheSettings settings, std::filesystem::path temp_dir);

    bool enabled() const { return settings_.configured; }
    bool read_enabled() const { return settings_.configured && settings_.read_enabled; }
    bool write_enabled() const { return settings_.configured && settings_.write_enabled; }
    bool strict() const { return settings_.strict; }
    const std::string& namespace_id() const { return settings_.namespace_id; }
    const RemoteCacheSettings& settings() const { return settings_; }

    void set_cancel_check(std::function<bool()> check) { cancel_check_ = std::move(check); }

    bool get_manifest(const std::string& key, CacheManifest& manifest, bool& found,
                      std::string& error);
    bool put_manifest(const CacheManifest& manifest, bool& conflict, std::string& error);
    bool head_object(const std::string& sha256, bool& exists, std::string& error);
    bool put_object(const std::string& sha256, const std::filesystem::path& source,
                    std::string& error, bool* uploaded = nullptr,
                    std::uint64_t* uploaded_bytes = nullptr);
    bool get_object_to_cache(const std::string& sha256, std::uint64_t expected_size,
                             TaskCache& cache, std::string& error,
                             std::uint64_t* downloaded_bytes = nullptr);
    bool query_objects(const std::vector<std::string>& digests,
                       std::vector<std::string>& missing, std::string& error);
    bool put_objects_batch(const std::vector<std::pair<std::string, std::filesystem::path>>& objects,
                           int workers, std::string& error,
                           std::uint64_t* uploaded_bytes = nullptr);
    bool get_objects_pack_to_cache(
        const std::vector<std::pair<std::string, std::uint64_t>>& objects,
        TaskCache& cache, std::string& error,
        std::uint64_t* downloaded_bytes = nullptr);

    bool sign_manifest(CacheManifest& manifest, std::string& error) const;
    bool verify_manifest_signature(const CacheManifest& manifest, std::string& error) const;
    static bool manifests_conflict(const CacheManifest& a, const CacheManifest& b);

    struct Stats {
        std::uint64_t manifest_hits = 0;
        std::uint64_t objects_downloaded = 0;
        std::uint64_t objects_uploaded = 0;
        std::uint64_t bytes_downloaded = 0;
        std::uint64_t bytes_uploaded = 0;
        std::uint64_t errors = 0;
        std::uint64_t conflicts = 0;
    };
    Stats stats() const;

private:
    struct RequestResult {
        bool ok = false;
        long status = 0;
        std::string error;
    };
    RequestResult request(const std::string& method, const std::string& url,
                          const std::filesystem::path& output_path,
                          const std::filesystem::path& upload_path,
                          const std::string& content_type, std::string& error);
    bool upload_object_put(const std::string& sha256, const std::filesystem::path& source,
                           std::string& error, bool* uploaded, std::uint64_t* uploaded_bytes);

    RemoteCacheSettings settings_;
    std::filesystem::path temp_dir_;
    std::string token_;
    std::string signing_key_;
    bool token_loaded_ = false;
    bool signing_key_loaded_ = false;
    mutable std::mutex stats_mutex_;
    mutable Stats stats_;
    std::function<bool()> cancel_check_;
    std::atomic<unsigned long long> request_counter_{0};
    std::mutex known_mutex_;
    std::set<std::string> known_objects_;
    std::set<std::string> damaged_objects_;
};

} // namespace nift::tasks
