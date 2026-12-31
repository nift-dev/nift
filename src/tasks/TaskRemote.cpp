#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC optimize("Os")
#endif
#include "TaskRemote.h"
#include "FileSystem.h"
#include "Proc.h"
#include "Sha256.h"
#include "Json.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <thread>
#include <sstream>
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
        } else if (method == "PUT" || method == "POST") {
            if (upload_path.empty()) {
                cleanup_auth();
                error = method + " request missing upload path";
                return result;
            }
            spec.args.insert(spec.args.end(), {"--request", method});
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
    return upload_object_put(sha256, source, error, uploaded, uploaded_bytes);
}

bool RemoteCacheClient::upload_object_put(const std::string& sha256,
                                          const fs::path& source, std::string& error,
                                          bool* uploaded, std::uint64_t* uploaded_bytes) {
    if (uploaded) *uploaded = false;
    if (uploaded_bytes) *uploaded_bytes = 0;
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

bool RemoteCacheClient::query_objects(const std::vector<std::string>& digests,
                                      std::vector<std::string>& missing,
                                      std::string& error) {
    missing.clear();
    error.clear();
    if (digests.empty()) return true;
    if (!read_enabled()) {
        missing = digests;
        return true;
    }
    json::Document body = json::Document::make_object();
    json::Document array = json::Document::make_array();
    for (const auto& digest : digests) {
        if (digest.size() != 64) { error = "invalid artifact digest"; return false; }
        array.push_back(digest);
    }
    body["digests"] = array;
    const fs::path request_file = temp_dir_ / ("query-" + std::to_string(request_counter_.load()) +
                                               "-" + std::to_string(current_process_id()) + ".json");
    const fs::path response_file = temp_dir_ / ("query-response-" +
                                                std::to_string(request_counter_.load()) + "-" +
                                                std::to_string(current_process_id()) + ".json");
    {
        std::ofstream out(request_file, std::ios::binary | std::ios::trunc);
        if (!out) { error = "cannot write remote query temporary file"; return false; }
        const std::string text = body.dump();
        out.write(text.data(), static_cast<std::streamsize>(text.size()));
        if (!out) { error = "cannot write remote query temporary file"; return false; }
    }
    const std::string url = [&]() {
        std::string base = settings_.base_url;
        while (!base.empty() && base.back() == '/') base.pop_back();
        return base + "/v1/" + settings_.namespace_id + "/objects/query";
    }();
    RequestResult result = request("POST", url, response_file, request_file,
                                   "application/json", error);
    std::error_code ignored;
    fs::remove(request_file, ignored);
    if (!result.ok || result.status != 200) {
        fs::remove(response_file, ignored);
        if (!result.ok && !error.empty()) return false;
        error = (result.status == 401 || result.status == 403)
            ? "remote cache authentication failed (HTTP " + std::to_string(result.status) + ")"
            : "remote cache object query failed (HTTP " + std::to_string(result.status) + ")";
        return false;
    }
    std::string text;
    if (!read_file_string(response_file, text)) {
        fs::remove(response_file, ignored);
        error = "cannot read remote object query response";
        return false;
    }
    fs::remove(response_file, ignored);
    json::Document document;
    if (!nift_json::parse(text, document, error) || !document.is_object() ||
        !document.has("missing") || !document["missing"].is_array()) {
        if (error.empty()) error = "invalid remote object query response";
        return false;
    }
    for (const auto& item : document["missing"].array) {
        if (!item.is_string() || item.string.size() != 64) {
            error = "invalid digest in remote object query response";
            return false;
        }
        missing.push_back(item.string);
    }
    return true;
}

bool RemoteCacheClient::put_objects_batch(
    const std::vector<std::pair<std::string, fs::path>>& objects, int workers,
    std::string& error, std::uint64_t* uploaded_bytes) {
    if (uploaded_bytes) *uploaded_bytes = 0;
    if (!write_enabled()) { error = "remote cache writes are disabled"; return false; }
    error.clear();
    std::map<std::string, fs::path> unique;
    for (const auto& item : objects) {
        if (item.first.size() != 64) { error = "invalid artifact digest"; return false; }
        unique.emplace(item.first, item.second);
    }
    if (unique.empty()) return true;
    std::vector<std::string> to_query;
    std::vector<std::pair<std::string, fs::path>> to_upload;
    {
        std::lock_guard<std::mutex> guard(known_mutex_);
        for (const auto& item : unique) {
            if (damaged_objects_.count(item.first)) {
                to_upload.push_back(item);
            } else if (!known_objects_.count(item.first)) {
                to_query.push_back(item.first);
            }
        }
    }
    if (read_enabled() && !to_query.empty()) {
        std::vector<std::string> missing;
        std::string query_error;
        bool query_ok = true;
        for (std::size_t offset = 0; offset < to_query.size(); offset += 4096) {
            const std::size_t end = std::min(to_query.size(), offset + 4096);
            std::vector<std::string> chunk(to_query.begin() + static_cast<long>(offset),
                                           to_query.begin() + static_cast<long>(end));
            std::vector<std::string> chunk_missing;
            if (!query_objects(chunk, chunk_missing, query_error)) {
                query_ok = false;
                break;
            }
            missing.insert(missing.end(), chunk_missing.begin(), chunk_missing.end());
        }
        if (query_ok) {
            {
                std::lock_guard<std::mutex> guard(known_mutex_);
                for (const auto& digest : to_query) known_objects_.insert(digest);
            }
            for (const auto& digest : missing) {
                const auto found = unique.find(digest);
                if (found != unique.end()) to_upload.emplace_back(found->first, found->second);
            }
        } else {
            // Older servers lack batch queries; fall back to individual uploads.
            if (query_error.find("authentication") != std::string::npos) {
                error = query_error;
                return false;
            }
            for (const auto& digest : to_query) {
                const auto found = unique.find(digest);
                if (found != unique.end()) to_upload.emplace_back(found->first, found->second);
            }
        }
    } else if (!read_enabled()) {
        for (const auto& digest : to_query) {
            const auto found = unique.find(digest);
            if (found != unique.end()) to_upload.emplace_back(found->first, found->second);
        }
    }
    if (to_upload.empty()) return true;
    if (to_upload.size() > 1) {
        const fs::path pack_path = temp_dir_ / ("objects-pack-" +
            std::to_string(request_counter_.load()) + "-" +
            std::to_string(current_process_id()) + ".bin");
        std::uint64_t pack_bytes = 0;
        bool pack_built = true;
        {
            std::ofstream pack_out(pack_path, std::ios::binary | std::ios::trunc);
            if (!pack_out) {
                pack_built = false;
            } else {
                std::vector<char> buffer(64 * 1024);
                for (const auto& item : to_upload) {
                    std::error_code size_ec;
                    const auto size = fs::file_size(item.second, size_ec);
                    if (size_ec) { pack_built = false; break; }
                    const std::string header = "sha256 " + item.first + " " +
                                               std::to_string(size) + "\n";
                    pack_out.write(header.data(), static_cast<std::streamsize>(header.size()));
                    std::ifstream source(item.second, std::ios::binary);
                    if (!source) { pack_built = false; break; }
                    while (source) {
                        source.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
                        const auto got = source.gcount();
                        if (got > 0)
                            pack_out.write(buffer.data(), got);
                    }
                    if (!source.eof()) { pack_built = false; break; }
                    pack_bytes += size;
                }
                if (pack_built && !pack_out) pack_built = false;
            }
        }
        if (pack_built) {
            const std::string url = [&]() {
                std::string base = settings_.base_url;
                while (!base.empty() && base.back() == '/') base.pop_back();
                return base + "/v1/" + settings_.namespace_id + "/objects/pack";
            }();
            std::string pack_error;
            RequestResult result = request("PUT", url, temp_dir_ / "put-status.tmp",
                                           pack_path, "application/octet-stream", pack_error);
            std::error_code ignored;
            fs::remove(pack_path, ignored);
            if (result.ok && (result.status == 200 || result.status == 201 || result.status == 204)) {
                {
                    std::lock_guard<std::mutex> guard(known_mutex_);
                    for (const auto& item : to_upload) {
                        known_objects_.insert(item.first);
                        damaged_objects_.erase(item.first);
                    }
                }
                std::lock_guard<std::mutex> guard(stats_mutex_);
                stats_.objects_uploaded += to_upload.size();
                stats_.bytes_uploaded += pack_bytes;
                if (uploaded_bytes) *uploaded_bytes = pack_bytes;
                return true;
            }
            if (result.status == 401 || result.status == 403) {
                error = "remote cache authentication failed (HTTP " +
                        std::to_string(result.status) + ")";
                return false;
            }
            // Fall back to individual uploads for older servers or pack rejection.
        } else {
            std::error_code ignored;
            fs::remove(pack_path, ignored);
        }
    }
    const int worker_count = std::max(1, std::min<int>(
        workers > 0 ? workers : 4, static_cast<int>(to_upload.size())));
    std::atomic<std::size_t> next{0};
    std::atomic<bool> failed{false};
    std::atomic<std::uint64_t> bytes_total{0};
    std::mutex error_mutex;
    std::string first_error;
    std::vector<std::thread> pool;
    for (int t = 0; t < worker_count; ++t) {
        pool.emplace_back([&]() {
            for (;;) {
                if (failed.load()) return;
                const std::size_t index = next.fetch_add(1, std::memory_order_relaxed);
                if (index >= to_upload.size()) return;
                bool uploaded = false;
                std::uint64_t uploaded_size = 0;
                std::string upload_error;
                if (!upload_object_put(to_upload[index].first, to_upload[index].second,
                                       upload_error, &uploaded, &uploaded_size)) {
                    std::lock_guard<std::mutex> guard(error_mutex);
                    if (first_error.empty()) first_error = upload_error;
                    failed.store(true);
                    return;
                }
                if (uploaded) bytes_total.fetch_add(uploaded_size, std::memory_order_relaxed);
            }
        });
    }
    for (auto& thread : pool) thread.join();
    if (failed.load()) {
        error = first_error.empty() ? "remote cache artifact upload failed" : first_error;
        return false;
    }
    if (uploaded_bytes) *uploaded_bytes = bytes_total.load();
    return true;
}

bool RemoteCacheClient::get_objects_pack_to_cache(
    const std::vector<std::pair<std::string, std::uint64_t>>& objects,
    TaskCache& cache, std::string& error, std::uint64_t* downloaded_bytes) {
    if (downloaded_bytes) *downloaded_bytes = 0;
    if (!read_enabled()) { error = "remote cache reads are disabled"; return false; }
    std::vector<std::pair<std::string, std::uint64_t>> unique;
    std::map<std::string, std::uint64_t> expected_map;
    for (const auto& item : objects) {
        if (item.first.size() != 64) { error = "invalid artifact digest"; return false; }
        if (expected_map.emplace(item.first, item.second).second)
            unique.push_back(item);
    }
    if (unique.empty()) return true;
    std::uint64_t bytes_downloaded = 0;
    for (std::size_t start = 0; start < unique.size();) {
        std::size_t end = start;
        std::uint64_t chunk_bytes = 0;
        while (end < unique.size() && end - start < 10000) {
            chunk_bytes += unique[end].second;
            ++end;
            if (chunk_bytes >= 64ULL * 1024 * 1024) break;
        }
        std::vector<std::pair<std::string, std::uint64_t>> chunk(
            unique.begin() + static_cast<long>(start), unique.begin() + static_cast<long>(end));
        json::Document body = json::Document::make_object();
        json::Document array = json::Document::make_array();
        for (const auto& item : chunk) array.push_back(item.first);
        body["digests"] = array;
        const fs::path request_file = temp_dir_ / ("pack-request-" +
            std::to_string(request_counter_.load()) + "-" + std::to_string(current_process_id()) + ".json");
        const fs::path response_file = temp_dir_ / ("pack-response-" +
            std::to_string(request_counter_.load()) + "-" + std::to_string(current_process_id()) + ".bin");
        {
            std::ofstream out(request_file, std::ios::binary | std::ios::trunc);
            if (!out) { error = "cannot write remote pack temporary request"; return false; }
            const std::string text = body.dump();
            out.write(text.data(), static_cast<std::streamsize>(text.size()));
            if (!out) { error = "cannot write remote pack temporary request"; return false; }
        }
        const std::string url = [&]() {
            std::string base = settings_.base_url;
            while (!base.empty() && base.back() == '/') base.pop_back();
            return base + "/v1/" + settings_.namespace_id + "/objects/pack";
        }();
        RequestResult result = request("POST", url, response_file, request_file,
                                       "application/json", error);
        std::error_code ignored;
        fs::remove(request_file, ignored);
        if (!result.ok || result.status != 200) {
            fs::remove(response_file, ignored);
            const bool auth_error = result.status == 401 || result.status == 403;
            if (!result.ok && !error.empty()) {
                if (auth_error) return false;
            }
            if (auth_error) {
                error = "remote cache authentication failed (HTTP " + std::to_string(result.status) + ")";
                return false;
            }
            // Fallback for servers without pack support.
            for (const auto& item : chunk) {
                std::uint64_t got = 0;
                if (!get_object_to_cache(item.first, item.second, cache, error, &got)) return false;
                bytes_downloaded += got;
            }
            start = end;
            continue;
        }
        std::ifstream in(response_file, std::ios::binary);
        if (!in) {
            fs::remove(response_file, ignored);
            error = "cannot read remote pack response";
            return false;
        }
        std::set<std::string> remaining;
        for (const auto& item : chunk) remaining.insert(item.first);
        bool pack_ok = true;
        std::string pack_error;
        std::string line;
        while (std::getline(in, line)) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (line.rfind("missing ", 0) == 0) {
                const std::string digest = line.substr(8);
                pack_error = "remote cache artifact is missing: " + digest;
                pack_ok = false;
                break;
            }
            if (line.rfind("sha256 ", 0) != 0) {
                pack_error = "invalid remote pack record";
                pack_ok = false;
                break;
            }
            std::istringstream header(line.substr(7));
            std::string digest, size_text;
            header >> digest >> size_text;
            std::uint64_t declared = 0;
            try { declared = std::stoull(size_text); } catch (...) {
                pack_error = "invalid remote pack object size";
                pack_ok = false;
                break;
            }
            const auto expected = expected_map.find(digest);
            if (digest.size() != 64 || expected == expected_map.end() ||
                !remaining.count(digest)) {
                pack_error = "invalid remote pack object header";
                pack_ok = false;
                break;
            }
            if (declared != expected->second) {
                {
                    std::lock_guard<std::mutex> guard(known_mutex_);
                    damaged_objects_.insert(digest);
                    known_objects_.erase(digest);
                }
                pack_error = "remote cache artifact size mismatch: " + digest;
                pack_ok = false;
                break;
            }
            const fs::path temp = temp_dir_ / ("pack-object-" + digest.substr(0, 16) + "-" +
                                               std::to_string(request_counter_.load()) + "-" +
                                               std::to_string(current_process_id()));
            {
                std::ofstream out(temp, std::ios::binary | std::ios::trunc);
                if (!out) {
                    pack_error = "cannot write remote pack object temporary file";
                    pack_ok = false;
                    break;
                }
                nift::crypto::Sha256 hasher;
                std::vector<char> buffer(64 * 1024);
                std::uint64_t remaining_bytes = declared;
                while (remaining_bytes > 0) {
                    const std::streamsize want = static_cast<std::streamsize>(
                        std::min<std::uint64_t>(remaining_bytes, buffer.size()));
                    in.read(buffer.data(), want);
                    const std::streamsize got = in.gcount();
                    if (got <= 0) {
                        pack_error = "truncated remote pack response";
                        pack_ok = false;
                        break;
                    }
                    hasher.update(buffer.data(), static_cast<std::size_t>(got));
                    out.write(buffer.data(), got);
                    remaining_bytes -= static_cast<std::uint64_t>(got);
                }
                out.close();
                std::error_code remove_ec;
                if (!pack_ok || !out) {
                    fs::remove(temp, remove_ec);
                    if (pack_ok) { pack_error = "cannot write remote pack object"; pack_ok = false; }
                    break;
                }
                if (nift::crypto::sha256_hex(hasher.finish()) != digest) {
                    fs::remove(temp, remove_ec);
                    pack_error = "remote cache artifact failed integrity verification: " + digest;
                    pack_ok = false;
                    {
                        std::lock_guard<std::mutex> guard(known_mutex_);
                        damaged_objects_.insert(digest);
                        known_objects_.erase(digest);
                    }
                    break;
                }
                if (!cache.install_verified_object(temp, digest, declared, pack_error)) {
                    fs::remove(temp, remove_ec);
                    pack_ok = false;
                    break;
                }
            }
            remaining.erase(digest);
            bytes_downloaded += declared;
            {
                std::lock_guard<std::mutex> guard(stats_mutex_);
                ++stats_.objects_downloaded;
                stats_.bytes_downloaded += declared;
            }
            {
                std::lock_guard<std::mutex> guard(known_mutex_);
                known_objects_.insert(digest);
                damaged_objects_.erase(digest);
            }
        }
        in.close();
        fs::remove(response_file, ignored);
        if (!pack_ok) { error = pack_error; return false; }
        if (!remaining.empty()) {
            error = "remote pack response omitted objects";
            return false;
        }
        start = end;
    }
    if (downloaded_bytes) *downloaded_bytes = bytes_downloaded;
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
