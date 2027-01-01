#include "Json.h"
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
#include <netdb.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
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


#ifndef _WIN32
struct ParsedHttpUrl {
    std::string host;
    int port = 80;
    std::string path = "/";
};

bool parse_http_url(const std::string& url, ParsedHttpUrl& parsed, std::string& error) {
    if (url.rfind("http://", 0) != 0) { error = "not a plain http URL"; return false; }
    const std::string rest = url.substr(7);
    const std::size_t slash = rest.find('/');
    const std::string authority = slash == std::string::npos ? rest : rest.substr(0, slash);
    parsed.path = slash == std::string::npos ? "/" : rest.substr(slash);
    if (authority.empty() || authority.find('@') != std::string::npos ||
        authority.find(' ') != std::string::npos || authority.find('\r') != std::string::npos ||
        authority.find('\n') != std::string::npos) {
        error = "invalid remote cache URL authority";
        return false;
    }
    if (!authority.empty() && authority.front() == '[') {
        const std::size_t close = authority.find(']');
        if (close == std::string::npos) { error = "invalid IPv6 remote cache URL"; return false; }
        parsed.host = authority.substr(1, close - 1);
        if (close + 1 < authority.size()) {
            if (authority[close + 1] != ':') { error = "invalid remote cache URL port"; return false; }
            try { parsed.port = std::stoi(authority.substr(close + 2)); }
            catch (...) { error = "invalid remote cache URL port"; return false; }
        }
    } else {
        const std::size_t colon = authority.rfind(':');
        if (colon != std::string::npos && authority.find(':') == colon) {
            parsed.host = authority.substr(0, colon);
            try {
                parsed.port = std::stoi(authority.substr(colon + 1));
            } catch (...) { error = "invalid remote cache URL port"; return false; }
        } else {
            parsed.host = authority;
        }
    }
    if (parsed.host.empty() || parsed.port <= 0 || parsed.port > 65535) {
        error = "invalid remote cache URL";
        return false;
    }
    return true;
}

struct PersistentConnection {
    int fd = -1;
    std::string host;
    int port = 0;
};

class PersistentHttpPool {
public:
    ~PersistentHttpPool() {
        std::lock_guard<std::mutex> guard(mutex_);
        for (auto& conn : idle_) if (conn.fd >= 0) ::close(conn.fd);
    }
    int acquire(const std::string& host, int port, int timeout_ms, std::string& error,
                bool fresh = false) {
        if (!fresh) {
            std::lock_guard<std::mutex> guard(mutex_);
            for (std::size_t i = 0; i < idle_.size(); ++i) {
                if (idle_[i].host == host && idle_[i].port == port) {
                    const int fd = idle_[i].fd;
                    idle_.erase(idle_.begin() + static_cast<std::ptrdiff_t>(i));
                    return fd;
                }
            }
        }
        struct addrinfo hints {};
        hints.ai_family = AF_UNSPEC;
        hints.ai_socktype = SOCK_STREAM;
        struct addrinfo* results = nullptr;
        const std::string port_text = std::to_string(port);
        if (::getaddrinfo(host.c_str(), port_text.c_str(), &hints, &results) != 0 || results == nullptr) {
            error = "cannot resolve remote cache host";
            return -1;
        }
        int fd = -1;
        for (struct addrinfo* ai = results; ai != nullptr; ai = ai->ai_next) {
#ifdef SOCK_CLOEXEC
            fd = ::socket(ai->ai_family, ai->ai_socktype | SOCK_CLOEXEC, ai->ai_protocol);
#else
            fd = ::socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
#endif
            if (fd < 0) continue;
#ifndef SOCK_CLOEXEC
            (void)::fcntl(fd, F_SETFD, FD_CLOEXEC);
#endif
            const int flags = ::fcntl(fd, F_GETFL, 0);
            if (flags >= 0) ::fcntl(fd, F_SETFL, flags | O_NONBLOCK);
            int rc = ::connect(fd, ai->ai_addr, ai->ai_addrlen);
            if (rc != 0 && errno == EINPROGRESS) {
                struct pollfd pfd { fd, POLLOUT, 0 };
                const int prc = ::poll(&pfd, 1, timeout_ms);
                if (prc > 0) {
                    int so_error = 0;
                    socklen_t length = sizeof(so_error);
                    if (::getsockopt(fd, SOL_SOCKET, SO_ERROR, &so_error, &length) == 0 && so_error == 0)
                        rc = 0;
                    else errno = so_error;
                } else {
                    errno = prc == 0 ? ETIMEDOUT : errno;
                }
            }
            if (rc == 0) {
                if (flags >= 0) ::fcntl(fd, F_SETFL, flags);
                break;
            }
            ::close(fd);
            fd = -1;
        }
        ::freeaddrinfo(results);
        if (fd < 0) error = "cannot connect to remote cache server: " + std::string(std::strerror(errno));
        return fd;
    }
    void release(int fd, const std::string& host, int port) {
        if (fd < 0) return;
        std::lock_guard<std::mutex> guard(mutex_);
        if (idle_.size() >= 32 || host.size() > 255) {
            ::close(fd);
            return;
        }
        PersistentConnection conn;
        conn.fd = fd;
        conn.host = host;
        conn.port = port;
        idle_.push_back(std::move(conn));
    }
    void discard(int fd) { if (fd >= 0) ::close(fd); }
private:
    std::mutex mutex_;
    std::vector<PersistentConnection> idle_;
};

PersistentHttpPool& persistent_http_pool() {
    static PersistentHttpPool* pool = new PersistentHttpPool();
    return *pool;
}

struct PersistentHttpResult {
    bool received = false;
    long status = 0;
    std::string error;
};

bool send_all(int fd, const char* data, std::size_t size, int timeout_ms, std::string& error) {
    std::size_t offset = 0;
    while (offset < size) {
        struct pollfd pfd { fd, POLLOUT, 0 };
        const int prc = ::poll(&pfd, 1, timeout_ms);
        if (prc <= 0) {
            error = prc == 0 ? "remote cache send timed out" : "remote cache send failed";
            return false;
        }
        const ssize_t written = ::send(fd, data + offset, size - offset, MSG_NOSIGNAL);
        if (written < 0 && errno == EINTR) continue;
        if (written <= 0) { error = "remote cache send failed"; return false; }
        offset += static_cast<std::size_t>(written);
    }
    return true;
}

bool recv_more(int fd, std::string& buffer, int timeout_ms, bool& eof, std::string& error) {
    eof = false;
    char chunk[65536];
    for (;;) {
        struct pollfd pfd { fd, POLLIN, 0 };
        const int prc = ::poll(&pfd, 1, timeout_ms);
        if (prc == 0) { error = "remote cache receive timed out"; return false; }
        if (prc < 0) {
            if (errno == EINTR) continue;
            error = "remote cache receive failed";
            return false;
        }
        const ssize_t got = ::recv(fd, chunk, sizeof(chunk), 0);
        if (got < 0 && errno == EINTR) continue;
        if (got < 0) { error = "remote cache receive failed"; return false; }
        if (got == 0) { eof = true; return true; }
        buffer.append(chunk, static_cast<std::size_t>(got));
        return true;
    }
}

PersistentHttpResult persistent_http_request(
    const std::string& method, const std::string& url,
    const fs::path& output_path, const fs::path& upload_path,
    const std::string& content_type, const std::string& token, int timeout_ms) {
    PersistentHttpResult result;
    ParsedHttpUrl parsed;
    if (!parse_http_url(url, parsed, result.error)) return result;
    std::uint64_t upload_size = 0;
    if (method == "PUT" || method == "POST") {
        std::error_code size_ec;
        upload_size = fs::file_size(upload_path, size_ec);
        if (size_ec) {
            result.error = "cannot read remote cache upload file";
            return result;
        }
    }
    const std::string host_header = parsed.host.find(':') != std::string::npos
        ? "[" + parsed.host + "]:" + std::to_string(parsed.port)
        : (parsed.port == 80 ? parsed.host : parsed.host + ":" + std::to_string(parsed.port));
    std::string request;
    request.reserve(512);
    request += method + " " + parsed.path + " HTTP/1.1\r\n";
    request += "Host: " + host_header + "\r\n";
    request += "User-Agent: nift-remote-cache/1\r\n";
    request += "Accept: */*\r\n";
    request += "Connection: keep-alive\r\n";
    if (!token.empty()) request += "Authorization: Bearer " + token + "\r\n";
    if (!content_type.empty()) request += "Content-Type: " + content_type + "\r\n";
    if (method == "PUT" || method == "POST")
        request += "Content-Length: " + std::to_string(upload_size) + "\r\n";
    request += "\r\n";
    for (int connection_attempt = 0; connection_attempt < 2; ++connection_attempt) {
        std::string connect_error;
        const int fd = persistent_http_pool().acquire(
            parsed.host, parsed.port, timeout_ms, connect_error, connection_attempt > 0);
        if (fd < 0) {
            result.error = connect_error.empty() ? "cannot connect to remote cache server" : connect_error;
            return result;
        }
        std::string send_error;
        bool sent = send_all(fd, request.data(), request.size(), timeout_ms, send_error);
        if (sent && (method == "PUT" || method == "POST") && upload_size > 0) {
            std::ifstream upload(upload_path, std::ios::binary);
            if (!upload) {
                persistent_http_pool().discard(fd);
                result.error = "cannot read remote cache upload file";
                return result;
            }
            char chunk[65536];
            while (sent && upload) {
                upload.read(chunk, static_cast<std::streamsize>(sizeof(chunk)));
                const std::streamsize got = upload.gcount();
                if (got > 0) sent = send_all(fd, chunk, static_cast<std::size_t>(got), timeout_ms, send_error);
            }
            if (sent && !upload.eof()) sent = false;
        }
        if (!sent) {
            persistent_http_pool().discard(fd);
            result.error = send_error.empty() ? "cannot send remote cache request" : send_error;
            if (connection_attempt == 0) continue;
            return result;
        }
        std::string buffer;
        std::string header_error;
        bool ok = true;
        std::size_t header_end = std::string::npos;
        while ((header_end = buffer.find("\r\n\r\n")) == std::string::npos) {
            bool got_eof = false;
            if (!recv_more(fd, buffer, timeout_ms, got_eof, header_error)) { ok = false; break; }
            if (got_eof) { header_error = "remote cache connection closed before response"; ok = false; break; }
        }
        if (!ok) {
            persistent_http_pool().discard(fd);
            result.error = header_error;
            if (connection_attempt == 0) continue;
            return result;
        }
        const std::string header_block = buffer.substr(0, header_end);
        buffer.erase(0, header_end + 4);
        std::istringstream header_stream(header_block);
        std::string status_line;
        if (!std::getline(header_stream, status_line)) {
            persistent_http_pool().discard(fd);
            result.error = "invalid remote cache HTTP response";
            if (connection_attempt == 0) continue;
            return result;
        }
        if (!status_line.empty() && status_line.back() == '\r') status_line.pop_back();
        long status = 0;
        if (status_line.rfind("HTTP/", 0) == 0) {
            const std::size_t space = status_line.find(' ');
            if (space != std::string::npos) {
                try { status = std::stol(status_line.substr(space + 1)); } catch (...) { status = 0; }
            }
        }
        if (status <= 0) {
            persistent_http_pool().discard(fd);
            result.error = "invalid remote cache HTTP status";
            if (connection_attempt == 0) continue;
            return result;
        }
        const bool http11 = status_line.rfind("HTTP/1.1", 0) == 0;
        long content_length = -1;
        bool chunked = false;
        bool connection_close = !http11;
        std::string line;
        while (std::getline(header_stream, line)) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            const std::size_t colon = line.find(':');
            if (colon == std::string::npos) continue;
            std::string name = line.substr(0, colon);
            std::transform(name.begin(), name.end(), name.begin(),
                           [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            std::string value = trim(line.substr(colon + 1));
            if (name == "content-length") {
                try { content_length = std::stol(value); } catch (...) { content_length = -1; }
            } else if (name == "transfer-encoding") {
                std::transform(value.begin(), value.end(), value.begin(),
                               [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
                if (value.find("chunked") != std::string::npos) chunked = true;
            } else if (name == "connection") {
                std::transform(value.begin(), value.end(), value.begin(),
                               [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
                if (value.find("close") != std::string::npos) connection_close = true;
                else if (value.find("keep-alive") != std::string::npos) connection_close = false;
            }
        }
        std::ofstream out;
        if (!output_path.empty()) {
            out.open(output_path, std::ios::binary | std::ios::trunc);
            if (!out) {
                persistent_http_pool().discard(fd);
                result.error = "cannot open remote cache response file";
                return result;
            }
        }
        auto write_body = [&](const char* data, std::size_t size) -> bool {
            if (output_path.empty()) return true;
            out.write(data, static_cast<std::streamsize>(size));
            return bool(out);
        };
        bool body_ok = true;
        bool read_to_eof = false;
        if (method != "HEAD") {
            if (chunked) {
                for (;;) {
                    std::size_t line_end = std::string::npos;
                    while ((line_end = buffer.find("\r\n")) == std::string::npos) {
                        bool got_eof = false;
                        if (!recv_more(fd, buffer, timeout_ms, got_eof, header_error) || got_eof) {
                            body_ok = false; break;
                        }
                    }
                    if (!body_ok) break;
                    const std::string size_line = buffer.substr(0, line_end);
                    buffer.erase(0, line_end + 2);
                    std::size_t chunk_size = 0;
                    try {
                        chunk_size = static_cast<std::size_t>(
                            std::stoull(size_line.substr(0, size_line.find(';')), nullptr, 16));
                    } catch (...) { body_ok = false; break; }
                    if (chunk_size == 0) {
                        std::size_t trailer_end = std::string::npos;
                        while (buffer.size() < 2 ||
                               !(buffer.compare(0, 2, "\r\n") == 0)) {
                            if ((trailer_end = buffer.find("\r\n\r\n")) != std::string::npos) break;
                            bool got_eof = false;
                            if (!recv_more(fd, buffer, timeout_ms, got_eof, header_error) || got_eof) {
                                body_ok = false; break;
                            }
                        }
                        if (!body_ok) break;
                        if (buffer.compare(0, 2, "\r\n") == 0) buffer.erase(0, 2);
                        else if (trailer_end != std::string::npos) buffer.erase(0, trailer_end + 4);
                        buffer.clear();
                        break;
                    }
                    std::size_t remaining = chunk_size;
                    while (remaining > 0) {
                        while (buffer.empty()) {
                            bool got_eof = false;
                            if (!recv_more(fd, buffer, timeout_ms, got_eof, header_error) || got_eof) {
                                body_ok = false; break;
                            }
                        }
                        if (!body_ok) break;
                        const std::size_t take = std::min<std::size_t>(remaining, buffer.size());
                        if (!write_body(buffer.data(), take)) { body_ok = false; break; }
                        buffer.erase(0, take);
                        remaining -= take;
                    }
                    if (!body_ok) break;
                    while (buffer.size() < 2) {
                        bool got_eof = false;
                        if (!recv_more(fd, buffer, timeout_ms, got_eof, header_error) || got_eof) {
                            body_ok = false; break;
                        }
                    }
                    if (!body_ok) break;
                    if (buffer.compare(0, 2, "\r\n") != 0) { body_ok = false; break; }
                    buffer.erase(0, 2);
                }
            } else if (content_length >= 0) {
                std::uint64_t remaining = static_cast<std::uint64_t>(content_length);
                while (remaining > 0) {
                    while (buffer.empty()) {
                        bool got_eof = false;
                        if (!recv_more(fd, buffer, timeout_ms, got_eof, header_error) || got_eof) {
                            body_ok = false; break;
                        }
                    }
                    if (!body_ok) break;
                    const std::size_t take = static_cast<std::size_t>(
                        std::min<std::uint64_t>(remaining, buffer.size()));
                    if (!write_body(buffer.data(), take)) { body_ok = false; break; }
                    buffer.erase(0, take);
                    remaining -= take;
                }
            } else {
                read_to_eof = true;
                connection_close = true;
                if (!buffer.empty() && !write_body(buffer.data(), buffer.size())) body_ok = false;
                buffer.clear();
                while (body_ok) {
                    bool got_eof = false;
                    if (!recv_more(fd, buffer, timeout_ms, got_eof, header_error)) { body_ok = false; break; }
                    if (got_eof) break;
                    if (!buffer.empty() && !write_body(buffer.data(), buffer.size())) { body_ok = false; break; }
                    buffer.clear();
                }
            }
        } else {
            // HEAD has no body; ignore any unread buffer (should be empty).
        }
        if (out) out.close();
        if (!body_ok) {
            persistent_http_pool().discard(fd);
            result.error = header_error.empty() ? "remote cache response body truncated" : header_error;
            if (connection_attempt == 0) continue;
            return result;
        }
        if (connection_close || read_to_eof) persistent_http_pool().discard(fd);
        else persistent_http_pool().release(fd, parsed.host, parsed.port);
        result.received = true;
        result.status = status;
        result.error.clear();
        return result;
    }
    return result;
}
#endif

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
#ifndef _WIN32
    const bool http_proxy_configured =
        std::getenv("http_proxy") != nullptr || std::getenv("HTTP_PROXY") != nullptr ||
        std::getenv("all_proxy") != nullptr || std::getenv("ALL_PROXY") != nullptr;
    if (url.rfind("http://", 0) == 0 && !http_proxy_configured) {
        const int max_attempts = std::max(0, settings_.retries) + 1;
        for (int attempt = 0; attempt < max_attempts; ++attempt) {
            if (cancel_check_ && cancel_check_()) { error = "cancelled"; return result; }
            if ((method == "PUT" || method == "POST") && upload_path.empty()) {
                error = method + " request missing upload path";
                return result;
            }
            if (method != "GET" && method != "HEAD" && method != "PUT" && method != "POST") {
                error = "unsupported remote cache HTTP method";
                return result;
            }
            const PersistentHttpResult direct = persistent_http_request(
                method, url, output_path, upload_path, content_type, token_,
                std::max(1, settings_.timeout_seconds) * 1000);
            if (direct.received) {
                const long status = direct.status;
                const bool transient_http = status == 408 || status == 429 || status >= 500;
                if (!transient_http) {
                    result.ok = true;
                    result.status = status;
                    return result;
                }
                result.status = status;
                result.error = "remote cache HTTP " + std::to_string(status);
            } else {
                result.status = 0;
                std::string detail = direct.error;
                if (!token_.empty()) {
                    std::size_t position = 0;
                    while ((position = detail.find(token_, position)) != std::string::npos) {
                        detail.replace(position, token_.size(), "[redacted]");
                        position += 10;
                    }
                }
                result.error = "remote cache transport error" +
                               (detail.empty() ? "" : ": " + detail);
            }
            if (attempt + 1 < max_attempts) {
                if (cancel_check_ && cancel_check_()) { error = "cancelled"; return result; }
                std::this_thread::sleep_for(std::chrono::milliseconds(25 * (attempt + 1)));
            }
        }
        error = result.error;
        {
            std::lock_guard<std::mutex> guard(stats_mutex_);
            ++stats_.errors;
        }
        return result;
    }
#endif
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
        struct PackItem {
            std::string digest;
            std::uint64_t declared = 0;
            std::string bytes;
        };
        std::vector<PackItem> items;
        items.reserve(chunk.size());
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
            PackItem item;
            item.digest = digest;
            item.declared = declared;
            item.bytes.resize(static_cast<std::size_t>(declared));
            if (declared > 0) {
                in.read(item.bytes.data(), static_cast<std::streamsize>(declared));
                if (in.gcount() != static_cast<std::streamsize>(declared)) {
                    pack_error = "truncated remote pack response";
                    pack_ok = false;
                    break;
                }
            }
            remaining.erase(digest);
            items.push_back(std::move(item));
        }
        in.close();
        fs::remove(response_file, ignored);
        if (!pack_ok) { error = pack_error; return false; }
        if (!remaining.empty()) {
            error = "remote pack response omitted objects";
            return false;
        }
        if (!items.empty()) {
            const unsigned worker_count = std::min<unsigned>(
                8, std::max<unsigned>(1, std::thread::hardware_concurrency()));
            const unsigned use_workers = std::min<unsigned>(
                worker_count, static_cast<unsigned>(items.size()));
            std::atomic<std::size_t> next{0};
            std::atomic<bool> failed{false};
            std::atomic<std::uint64_t> chunk_bytes{0};
            std::atomic<std::uint64_t> chunk_objects{0};
            std::mutex failure_mutex;
            std::string first_error;
            auto fail = [&](const std::string& message) {
                std::lock_guard<std::mutex> guard(failure_mutex);
                if (first_error.empty()) first_error = message;
                failed.store(true);
            };
            auto pack_worker = [&]() {
                for (;;) {
                    if (failed.load(std::memory_order_relaxed) || (cancel_check_ && cancel_check_()))
                        return;
                    const std::size_t index = next.fetch_add(1, std::memory_order_relaxed);
                    if (index >= items.size()) return;
                    const PackItem& item = items[index];
                    const fs::path temp = temp_dir_ / ("pack-object-" +
                        item.digest.substr(0, 16) + "-" +
                        std::to_string(request_counter_.load()) + "-" +
                        std::to_string(current_process_id()) + "-" +
                        std::to_string(index));
                    {
                        std::ofstream out(temp, std::ios::binary | std::ios::trunc);
                        if (!out) {
                            fail("cannot write remote pack object temporary file");
                            return;
                        }
                        if (!item.bytes.empty())
                            out.write(item.bytes.data(),
                                      static_cast<std::streamsize>(item.bytes.size()));
                        out.close();
                        if (!out) {
                            std::error_code remove_ec;
                            fs::remove(temp, remove_ec);
                            fail("cannot write remote pack object");
                            return;
                        }
                    }
                    nift::crypto::Sha256 hasher;
                    if (!item.bytes.empty())
                        hasher.update(item.bytes.data(), item.bytes.size());
                    std::error_code remove_ec;
                    if (nift::crypto::sha256_hex(hasher.finish()) != item.digest) {
                        fs::remove(temp, remove_ec);
                        {
                            std::lock_guard<std::mutex> guard(known_mutex_);
                            damaged_objects_.insert(item.digest);
                            known_objects_.erase(item.digest);
                        }
                        fail("remote cache artifact failed integrity verification: " + item.digest);
                        return;
                    }
                    std::string install_error;
                    if (!cache.install_verified_object(temp, item.digest, item.declared, install_error)) {
                        fs::remove(temp, remove_ec);
                        fail(install_error.empty() ? "cannot install remote cache object" : install_error);
                        return;
                    }
                    chunk_objects.fetch_add(1, std::memory_order_relaxed);
                    chunk_bytes.fetch_add(item.declared, std::memory_order_relaxed);
                    {
                        std::lock_guard<std::mutex> guard(known_mutex_);
                        known_objects_.insert(item.digest);
                        damaged_objects_.erase(item.digest);
                    }
                }
            };
            std::vector<std::thread> pool;
            pool.reserve(use_workers);
            for (unsigned t = 0; t < use_workers; ++t) pool.emplace_back(pack_worker);
            for (auto& thread : pool) thread.join();
            if (failed.load()) {
                error = first_error.empty() ? "cannot install remote pack objects" : first_error;
                return false;
            }
            const std::uint64_t installed_objects = chunk_objects.load();
            const std::uint64_t installed_bytes = chunk_bytes.load();
            bytes_downloaded += installed_bytes;
            {
                std::lock_guard<std::mutex> guard(stats_mutex_);
                stats_.objects_downloaded += installed_objects;
                stats_.bytes_downloaded += installed_bytes;
            }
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
