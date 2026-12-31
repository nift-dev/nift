#include "TaskRemote.h"
#include "FileSystem.h"
#include "Proc.h"
#include "Sha256.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <thread>
#ifndef _WIN32
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace fs = std::filesystem;

namespace nift::tasks {

namespace {

std::string hmac_sha256_hex(const std::string& key_in, const std::string& data) {
    std::string key = key_in;
    if (key.size() > 64) {
        const auto digest = nift::crypto::sha256_bytes(key.data(), key.size());
        key.assign(reinterpret_cast<const char*>(digest.data()), digest.size());
    }
    key.resize(64, '\0');
    std::string ipad(64, '\x36');
    std::string opad(64, '\x5c');
    for (std::size_t i = 0; i < 64; ++i) {
        ipad[i] = static_cast<char>(static_cast<unsigned char>(ipad[i]) ^
                                    static_cast<unsigned char>(key[i]));
        opad[i] = static_cast<char>(static_cast<unsigned char>(opad[i]) ^
                                    static_cast<unsigned char>(key[i]));
    }
    nift::crypto::Sha256 inner;
    inner.update(ipad.data(), ipad.size());
    inner.update(data.data(), data.size());
    const auto inner_digest = inner.finish();
    nift::crypto::Sha256 outer;
    outer.update(opad.data(), opad.size());
    outer.update(inner_digest.data(), inner_digest.size());
    return nift::crypto::sha256_hex(outer.finish());
}

std::string signing_payload(const CacheManifest& manifest) {
    std::string out;
    auto append_u64 = [&](std::uint64_t value) {
        for (int i = 0; i < 8; ++i) out.push_back(static_cast<char>((value >> (i * 8)) & 0xff));
    };
    auto field = [&](const std::string& value) {
        append_u64(value.size());
        out += value;
    };
    field("nift-remote-manifest-signature-v1");
    field(std::to_string(manifest.schema));
    field(manifest.key);
    field(manifest.task);
    field(manifest.platform);
    field(manifest.command_sha);
    field(manifest.config_sha);
    field(std::to_string(manifest.exit_code));
    field(manifest.outputless ? "1" : "0");
    auto outputs = manifest.outputs;
    std::sort(outputs.begin(), outputs.end(), [](const OutputEntry& a, const OutputEntry& b) {
        return a.path < b.path;
    });
    field(std::to_string(outputs.size()));
    for (const auto& entry : outputs) {
        field(entry.path);
        field(entry.type);
        field(std::to_string(entry.size));
        field(entry.sha256);
        field(std::to_string(entry.mode));
        field(entry.link_target);
        field(entry.link_directory ? "1" : "0");
    }
    return out;
}

std::string trim(std::string value) {
    while (!value.empty() && (value.back() == '\n' || value.back() == '\r' ||
                              value.back() == ' ' || value.back() == '\t'))
        value.pop_back();
    std::size_t start = 0;
    while (start < value.size() && (value[start] == ' ' || value[start] == '\t')) ++start;
    return value.substr(start);
}

unsigned long long current_process_id() {
#ifdef _WIN32
    return static_cast<unsigned long long>(GetCurrentProcessId());
#else
    return static_cast<unsigned long long>(getpid());
#endif
}

bool read_file_string(const fs::path& path, std::string& out) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return false;
    out.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    return true;
}

bool write_token_config(const fs::path& path, const std::string& token, std::string& error) {
    for (unsigned char c : token) {
        if (c == '\r' || c == '\n' || c == '\0') {
            error = "remote cache token contains an invalid control character";
            return false;
        }
    }
    std::string escaped;
    for (char c : token) {
        if (c == '"' || c == '\\') escaped.push_back('\\');
        escaped.push_back(c);
    }
    const std::string contents = "header = \"Authorization: Bearer " + escaped + "\"\n";
#ifndef _WIN32
    const int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0) { error = "cannot create remote authentication configuration"; return false; }
    const ssize_t written = ::write(fd, contents.data(), contents.size());
    ::close(fd);
    if (written != static_cast<ssize_t>(contents.size())) {
        std::error_code ignored;
        fs::remove(path, ignored);
        error = "cannot write remote authentication configuration";
        return false;
    }
    return true;
#else
    {
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        if (!out) { error = "cannot create remote authentication configuration"; return false; }
        out.write(contents.data(), static_cast<std::streamsize>(contents.size()));
        if (!out) { error = "cannot write remote authentication configuration"; return false; }
    }
    std::error_code ec;
    fs::permissions(path, fs::perms::owner_read | fs::perms::owner_write,
                    fs::perm_options::replace, ec);
    return true;
#endif
}

bool same_outputs(const std::vector<OutputEntry>& a, const std::vector<OutputEntry>& b) {
    if (a.size() != b.size()) return false;
    auto sorted_a = a;
    auto sorted_b = b;
    auto less = [](const OutputEntry& x, const OutputEntry& y) { return x.path < y.path; };
    std::sort(sorted_a.begin(), sorted_a.end(), less);
    std::sort(sorted_b.begin(), sorted_b.end(), less);
    for (std::size_t i = 0; i < sorted_a.size(); ++i) {
        const auto& x = sorted_a[i];
        const auto& y = sorted_b[i];
        if (x.path != y.path || x.type != y.type || x.size != y.size ||
            x.sha256 != y.sha256 || x.mode != y.mode || x.link_target != y.link_target ||
            x.link_directory != y.link_directory)
            return false;
    }
    return true;
}

} // namespace

RemoteCacheClient::RemoteCacheClient(RemoteCacheSettings settings, fs::path temp_dir)
    : settings_(std::move(settings)), temp_dir_(std::move(temp_dir)) {
    if (settings_.namespace_id.empty()) settings_.namespace_id = "default";
}

bool RemoteCacheClient::sign_manifest(CacheManifest& manifest, std::string& error) const {
    if (settings_.signing_key_env.empty()) return true;
    const char* key = std::getenv(settings_.signing_key_env.c_str());
    if (key == nullptr || *key == '\0') {
        if (settings_.sign_required) {
            error = "remote cache signing key is not configured";
            return false;
        }
        return true;
    }
    manifest.signature_alg = "hmac-sha256";
    manifest.signature = hmac_sha256_hex(std::string(key), signing_payload(manifest));
    return true;
}

bool RemoteCacheClient::verify_manifest_signature(const CacheManifest& manifest,
                                                  std::string& error) const {
    const char* key = nullptr;
    if (!settings_.signing_key_env.empty())
        key = std::getenv(settings_.signing_key_env.c_str());
    const bool has_key = key != nullptr && *key != '\0';
    if (manifest.signature.empty()) {
        if (settings_.sign_required) {
            error = "remote cache manifest is unsigned but signatures are required";
            return false;
        }
        return true;
    }
    if (!has_key) {
        if (settings_.sign_required) {
            error = "remote cache signing key is not configured";
            return false;
        }
        return true;
    }
    if (manifest.signature_alg != "hmac-sha256") {
        error = "remote cache manifest uses an unsupported signature algorithm";
        return false;
    }
    const std::string expected = hmac_sha256_hex(std::string(key), signing_payload(manifest));
    if (expected != manifest.signature) {
        error = "remote cache manifest signature verification failed";
        return false;
    }
    return true;
}

bool RemoteCacheClient::manifests_conflict(const CacheManifest& a, const CacheManifest& b) {
    return a.schema != b.schema || a.key != b.key || a.task != b.task ||
           a.platform != b.platform || a.command_sha != b.command_sha ||
           a.config_sha != b.config_sha || a.exit_code != b.exit_code ||
           a.outputless != b.outputless || !same_outputs(a.outputs, b.outputs);
}

RemoteCacheClient::RequestResult RemoteCacheClient::request(
    const std::string& method, const std::string& url,
    const fs::path& output_path, const fs::path& upload_path,
    const std::string& content_type, std::string& error) {
    RequestResult result;
    error.clear();
    if (url.rfind("http://", 0) != 0 && url.rfind("https://", 0) != 0) {
        error = "remote cache URL must use http:// or https://";
        return result;
    }
    if (url.find('\n') != std::string::npos || url.find('\r') != std::string::npos ||
        url.find(' ') != std::string::npos) {
        error = "remote cache URL contains invalid characters";
        return result;
    }
    if (!token_loaded_) {
        token_loaded_ = true;
        if (!settings_.token_env.empty()) {
            const char* value = std::getenv(settings_.token_env.c_str());
            if (value != nullptr) token_ = value;
        }
    }
    if (cancel_check_ && cancel_check_()) { error = "cancelled"; return result; }
    std::error_code dir_ec;
    fs::create_directories(temp_dir_, dir_ec);
    if (dir_ec) { error = "cannot create remote cache temporary directory"; return result; }
    const unsigned long long sequence = request_counter_.fetch_add(1, std::memory_order_relaxed);
    fs::path auth_config;
    if (!token_.empty()) {
        auth_config = temp_dir_ / ("remote-auth-" + std::to_string(sequence) + ".conf");
        if (!write_token_config(auth_config, token_, error)) return result;
    }
    auto cleanup_auth = [&]() {
        if (!auth_config.empty()) {
            std::error_code ignored;
            fs::remove(auth_config, ignored);
        }
    };

    const int max_attempts = std::max(0, settings_.retries) + 1;
    for (int attempt = 0; attempt < max_attempts; ++attempt) {
        if (cancel_check_ && cancel_check_()) {
            cleanup_auth();
            error = "cancelled";
            return result;
        }
        std::string curl_path;
        if (!nift_find_executable("curl", curl_path)) curl_path = "curl";
        ProcessSpec spec;
        spec.program = curl_path;
        spec.cwd = temp_dir_.parent_path().empty() ? temp_dir_ : temp_dir_.parent_path();
        spec.args = {"--silent", "--show-error", "--max-redirs", "0",
                     "--header", "Expect:",
                     "--connect-timeout", std::to_string(std::max(1, std::min(settings_.timeout_seconds, 10))),
                     "--max-time", std::to_string(std::max(1, settings_.timeout_seconds)),
                     "--write-out", "%{http_code}"};
        if (!auth_config.empty()) {
            spec.args.push_back("--config");
            spec.args.push_back(auth_config.string());
        }
        if (!settings_.ca_path.empty()) {
            spec.args.push_back("--cacert");
            spec.args.push_back(settings_.ca_path);
        }
        if (method == "GET") {
            spec.args.insert(spec.args.end(), {"--request", "GET", "--output", output_path.string()});
        } else if (method == "HEAD") {
            spec.args.insert(spec.args.end(), {"--request", "HEAD", "--output", output_path.string()});
        } else if (method == "PUT") {
            if (upload_path.empty()) {
                cleanup_auth();
                error = "PUT request missing upload path";
                return result;
            }
            spec.args.insert(spec.args.end(), {"--request", "PUT"});
            if (!output_path.empty())
                spec.args.insert(spec.args.end(), {"--output", output_path.string()});
            if (content_type == "application/json") {
                spec.args.insert(spec.args.end(), {"--data-binary", "@" + upload_path.string()});
            } else {
                spec.args.insert(spec.args.end(), {"--upload-file", upload_path.string()});
            }
            if (!content_type.empty())
                spec.args.insert(spec.args.end(), {"--header", "Content-Type: " + content_type});
        } else {
            cleanup_auth();
            error = "unsupported remote cache HTTP method";
            return result;
        }
        spec.args.push_back(url);
        const ProcessResult process = nift_run_process(spec, true, false, 1024 * 1024);
        if (cancel_check_ && cancel_check_()) {
            cleanup_auth();
            error = "cancelled";
            return result;
        }
        long status = 0;
        try {
            const std::string status_text = trim(process.out);
            if (!status_text.empty()) status = std::stol(status_text);
        } catch (...) {
            status = 0;
        }
        const bool have_status = process.launched && status > 0;
        const bool clean_transport = process.launched && process.exit_code == 0 && status > 0;
        // A 4xx/5xx response with a slightly truncated error body still carries a
        // meaningful HTTP status (and often means the server rejected the upload
        // before reading its body). Only 2xx responses require a clean transfer.
        const bool usable_http_error = have_status && !clean_transport && status >= 400;
        const bool transport_ok = clean_transport || usable_http_error;
        const bool transient_http = status == 408 || status == 429 || status >= 500;
        if (transport_ok && !transient_http) {
            cleanup_auth();
            result.ok = true;
            result.status = status;
            return result;
        }
        if (transport_ok && transient_http) {
            result.error = "remote cache HTTP " + std::to_string(status);
        } else {
            std::string detail = trim(process.err);
            if (!process.launched) detail = process.error.empty() ? "failed to launch curl" : process.error;
            if (!token_.empty()) {
                std::size_t position = 0;
                while ((position = detail.find(token_, position)) != std::string::npos) {
                    detail.replace(position, token_.size(), "[redacted]");
                    position += 10;
                }
            }
            if (detail.size() > 240) detail.resize(240);
            result.error = "remote cache transport error" + (detail.empty() ? "" : ": " + detail);
        }
        result.status = status;
        if (attempt + 1 < max_attempts) {
            if (cancel_check_ && cancel_check_()) {
                cleanup_auth();
                error = "cancelled";
                return result;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(25 * (attempt + 1)));
        }
    }
    cleanup_auth();
    error = result.error;
    {
        std::lock_guard<std::mutex> guard(stats_mutex_);
        ++stats_.errors;
    }
    return result;
}

bool RemoteCacheClient::get_manifest(const std::string& key, CacheManifest& manifest,
                                     bool& found, std::string& error) {
    found = false;
    if (!read_enabled()) { error = "remote cache reads are disabled"; return false; }
    if (key.size() != 64) { error = "invalid cache key"; return false; }
    const fs::path body = temp_dir_ / ("manifest-" + std::to_string(request_counter_.load()) + "-" +
                                       std::to_string(current_process_id()) + ".json");
    const std::string url = [&]() {
        std::string base = settings_.base_url;
        while (!base.empty() && base.back() == '/') base.pop_back();
        return base + "/v1/" + settings_.namespace_id + "/entries/" + key;
    }();
    error.clear();
    RequestResult result = request("GET", url, body, {}, "", error);
    if (!result.ok || result.status != 200) {
        if (!result.ok && !error.empty()) return false;
        std::error_code remove_ignored;
        fs::remove(body, remove_ignored);
        if (result.status == 404) return true;
        if (result.status == 401 || result.status == 403) {
            error = "remote cache authentication failed (HTTP " + std::to_string(result.status) + ")";
        } else {
            error = "remote cache manifest lookup failed (HTTP " + std::to_string(result.status) + ")";
        }
        return false;
    }
    std::string text;
    if (!read_file_string(body, text)) {
        error = "cannot read remote cache manifest response";
        std::error_code ignored;
        fs::remove(body, ignored);
        return false;
    }
    std::error_code ignored;
    fs::remove(body, ignored);
    if (!TaskCache::parse_manifest_text(text, key, manifest, error)) {
        error = "invalid remote cache manifest: " + error;
        return false;
    }
    if (!verify_manifest_signature(manifest, error)) return false;
    found = true;
    {
        std::lock_guard<std::mutex> guard(stats_mutex_);
        ++stats_.manifest_hits;
    }
    return true;
}

bool RemoteCacheClient::put_manifest(const CacheManifest& manifest_input, bool& conflict,
                                     std::string& error) {
    conflict = false;
    if (!write_enabled()) { error = "remote cache writes are disabled"; return false; }
    CacheManifest manifest = manifest_input;
    if (!sign_manifest(manifest, error)) return false;
    const std::string url = [&]() {
        std::string base = settings_.base_url;
        while (!base.empty() && base.back() == '/') base.pop_back();
        return base + "/v1/" + settings_.namespace_id + "/entries/" + manifest.key;
    }();
    // Detect conflicting valid-looking results under the same immutable key.
    CacheManifest existing;
    if (!manifest.schema) { error = "invalid manifest"; return false; }
    {
        // Look up an existing manifest directly without bumping read stats when
        // remote reads are disabled; write-only caches still check via server
        // conflict handling below.
        if (read_enabled()) {
            bool found = false;
            std::string lookup_error;
            CacheManifest check_manifest;
            if (!get_manifest(manifest.key, check_manifest, found, lookup_error)) {
                error = lookup_error;
                return false;
            }
            if (found) {
                if (!verify_manifest_signature(check_manifest, lookup_error)) {
                    error = "existing remote cache manifest failed verification: " + lookup_error;
                    return false;
                }
                if (manifests_conflict(check_manifest, manifest)) {
                    conflict = true;
                    {
                        std::lock_guard<std::mutex> guard(stats_mutex_);
                        ++stats_.conflicts;
                    }
                    error = "conflicting remote cache result already exists for key " + manifest.key;
                    return false;
                }
                return true;
            }
        }
    }
    const fs::path body = temp_dir_ / ("manifest-put-" + std::to_string(request_counter_.load()) + "-" +
                                       std::to_string(current_process_id()) + ".json");
    {
        std::ofstream out(body, std::ios::binary | std::ios::trunc);
        if (!out) { error = "cannot write remote cache manifest temporary file"; return false; }
        const std::string text = TaskCache::serialize_manifest(manifest);
        out.write(text.data(), static_cast<std::streamsize>(text.size()));
        if (!out) { error = "cannot write remote cache manifest temporary file"; return false; }
    }
    RequestResult result = request("PUT", url, temp_dir_ / "put-status.tmp", body,
                                   "application/json", error);
    std::error_code ignored;
    fs::remove(body, ignored);
    if (!result.ok) {
        if (error.empty()) {
            if (result.status == 409) {
                conflict = true;
                error = "remote cache rejected a conflicting manifest";
                std::lock_guard<std::mutex> guard(stats_mutex_);
                ++stats_.conflicts;
            } else if (result.status == 401 || result.status == 403) {
                error = "remote cache authentication failed (HTTP " + std::to_string(result.status) + ")";
            } else {
                error = "remote cache manifest publication failed (HTTP " + std::to_string(result.status) + ")";
            }
        }
        return false;
    }
    if (result.status != 200 && result.status != 201 && result.status != 204) {
        error = "remote cache manifest publication failed (HTTP " + std::to_string(result.status) + ")";
        return false;
    }
    return true;
}

bool RemoteCacheClient::head_object(const std::string& sha256, bool& exists,
                                    std::string& error) {
    exists = false;
    if (sha256.size() != 64) { error = "invalid artifact digest"; return false; }
    const std::string url = [&]() {
        std::string base = settings_.base_url;
        while (!base.empty() && base.back() == '/') base.pop_back();
        return base + "/v1/" + settings_.namespace_id + "/objects/" + sha256;
    }();
    const fs::path body = temp_dir_ / ("head-" + std::to_string(request_counter_.load()) + "-" +
                                       std::to_string(current_process_id()));
    RequestResult result = request("HEAD", url, body, {}, "", error);
    std::error_code ignored;
    fs::remove(body, ignored);
    if (!result.ok) {
        if (!error.empty()) return false;
        if (result.status == 404) return true;
        if (result.status == 405 || result.status == 501) return true;
        error = "remote cache artifact lookup failed (HTTP " + std::to_string(result.status) + ")";
        return false;
    }
    if (result.status == 200) exists = true;
    else if (result.status == 404) exists = false;
    else {
        error = "remote cache artifact lookup failed (HTTP " + std::to_string(result.status) + ")";
        return false;
    }
    return true;
}

bool RemoteCacheClient::put_object(const std::string& sha256,
                                   const fs::path& source, std::string& error,
                                   bool* uploaded, std::uint64_t* uploaded_bytes) {
    if (uploaded) *uploaded = false;
    if (uploaded_bytes) *uploaded_bytes = 0;
    if (!write_enabled()) { error = "remote cache writes are disabled"; return false; }
    if (sha256.size() != 64) { error = "invalid artifact digest"; return false; }
    bool damaged = false;
    {
        std::lock_guard<std::mutex> guard(known_mutex_);
        damaged = damaged_objects_.count(sha256) != 0;
        if (!damaged && known_objects_.count(sha256)) return true;
    }
    bool exists = false;
    if (!damaged) {
        if (!head_object(sha256, exists, error)) return false;
        if (exists) {
            std::lock_guard<std::mutex> guard(known_mutex_);
            known_objects_.insert(sha256);
            return true;
        }
    }
    const std::string url = [&]() {
        std::string base = settings_.base_url;
        while (!base.empty() && base.back() == '/') base.pop_back();
        return base + "/v1/" + settings_.namespace_id + "/objects/" + sha256;
    }();
    RequestResult result = request("PUT", url, temp_dir_ / "put-status.tmp", source,
                                   "application/octet-stream", error);
    if (!result.ok) {
        if (error.empty())
            error = "remote cache artifact upload failed (HTTP " + std::to_string(result.status) + ")";
        return false;
    }
    if (result.status != 200 && result.status != 201 && result.status != 204) {
        error = "remote cache artifact upload failed (HTTP " + std::to_string(result.status) + ")";
        return false;
    }
    std::error_code size_ec;
    const auto size = fs::file_size(source, size_ec);
    if (uploaded) *uploaded = true;
    if (!size_ec) {
        if (uploaded_bytes) *uploaded_bytes = size;
        std::lock_guard<std::mutex> guard(stats_mutex_);
        ++stats_.objects_uploaded;
        stats_.bytes_uploaded += size;
    }
    {
        std::lock_guard<std::mutex> guard(known_mutex_);
        known_objects_.insert(sha256);
        damaged_objects_.erase(sha256);
    }
    return true;
}

bool RemoteCacheClient::get_object_to_cache(const std::string& sha256,
                                            std::uint64_t expected_size,
                                            TaskCache& cache, std::string& error,
                                            std::uint64_t* downloaded_bytes) {
    if (downloaded_bytes) *downloaded_bytes = 0;
    if (!read_enabled()) { error = "remote cache reads are disabled"; return false; }
    if (sha256.size() != 64) { error = "invalid artifact digest"; return false; }
    const std::string url = [&]() {
        std::string base = settings_.base_url;
        while (!base.empty() && base.back() == '/') base.pop_back();
        return base + "/v1/" + settings_.namespace_id + "/objects/" + sha256;
    }();
    const fs::path temp = temp_dir_ / ("object-" + sha256.substr(0, 16) + "-" +
                                       std::to_string(request_counter_.load()) + "-" +
                                       std::to_string(current_process_id()));
    RequestResult result = request("GET", url, temp, {}, "", error);
    if (!result.ok) {
        if (error.empty()) {
            if (result.status == 404) error = "remote cache artifact is missing: " + sha256;
            else if (result.status == 401 || result.status == 403)
                error = "remote cache authentication failed (HTTP " + std::to_string(result.status) + ")";
            else
                error = "remote cache artifact download failed (HTTP " + std::to_string(result.status) + ")";
        }
        std::error_code ignored;
        fs::remove(temp, ignored);
        return false;
    }
    if (result.status != 200) {
        std::error_code ignored;
        fs::remove(temp, ignored);
        error = "remote cache artifact download failed (HTTP " + std::to_string(result.status) + ")";
        return false;
    }
    std::error_code ec;
    const auto actual_size = fs::file_size(temp, ec);
    if (ec || actual_size != expected_size) {
        std::error_code ignored;
        fs::remove(temp, ignored);
        error = "remote cache artifact size mismatch: " + sha256;
        {
            std::lock_guard<std::mutex> guard(known_mutex_);
            damaged_objects_.insert(sha256);
            known_objects_.erase(sha256);
        }
        return false;
    }
    const auto verified = nift::crypto::sha256_file(temp);
    if (!verified.ok() || verified.size != expected_size ||
        nift::crypto::sha256_hex(verified.digest) != sha256) {
        std::error_code ignored;
        fs::remove(temp, ignored);
        error = "remote cache artifact failed integrity verification: " + sha256;
        {
            std::lock_guard<std::mutex> guard(known_mutex_);
            damaged_objects_.insert(sha256);
            known_objects_.erase(sha256);
        }
        return false;
    }
    if (!cache.install_verified_object(temp, sha256, expected_size, error)) {
        std::error_code ignored;
        fs::remove(temp, ignored);
        return false;
    }
    if (downloaded_bytes) *downloaded_bytes = expected_size;
    {
        std::lock_guard<std::mutex> guard(stats_mutex_);
        ++stats_.objects_downloaded;
        stats_.bytes_downloaded += expected_size;
    }
    {
        std::lock_guard<std::mutex> guard(known_mutex_);
        known_objects_.insert(sha256);
        damaged_objects_.erase(sha256);
    }
    return true;
}

RemoteCacheClient::Stats RemoteCacheClient::stats() const {
    std::lock_guard<std::mutex> guard(stats_mutex_);
    return stats_;
}

} // namespace nift::tasks
