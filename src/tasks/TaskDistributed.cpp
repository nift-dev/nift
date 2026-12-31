#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC optimize("Os")
#endif
#include "TaskDistributed.h"
#include "TaskFiles.h"
#include "Proc.h"
#include "Sha256.h"
#include "Json.h"
#include "FileSystem.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <mutex>
#include <thread>
#ifndef _WIN32
#include <fcntl.h>
#include <limits.h>
#include <unistd.h>
#else
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace fs = std::filesystem;

namespace nift::tasks {

namespace {

std::atomic<unsigned long long> http_counter{0};

unsigned long long process_id() {
#ifdef _WIN32
    return static_cast<unsigned long long>(GetCurrentProcessId());
#else
    return static_cast<unsigned long long>(getpid());
#endif
}

bool read_text(const fs::path& path, std::string& out) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return false;
    out.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    return true;
}

bool write_token_conf(const fs::path& path, const std::string& token, std::string& error) {
    for (unsigned char c : token)
        if (c == '\r' || c == '\n' || c == '\0') {
            error = "coordinator token contains an invalid control character";
            return false;
        }
    std::string escaped;
    for (char c : token) {
        if (c == '"' || c == '\\') escaped.push_back('\\');
        escaped.push_back(c);
    }
    const std::string contents = "header = \"Authorization: Bearer " + escaped + "\"\n";
#ifndef _WIN32
    const int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0) { error = "cannot create coordinator authentication file"; return false; }
    const ssize_t written = ::write(fd, contents.data(), contents.size());
    ::close(fd);
    if (written != static_cast<ssize_t>(contents.size())) {
        error = "cannot write coordinator authentication file";
        return false;
    }
    return true;
#else
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(contents.data(), static_cast<std::streamsize>(contents.size()));
    return static_cast<bool>(out);
#endif
}

struct HttpOutcome { bool ok = false; long status = 0; std::string body; };

HttpOutcome http_call(const CoordinatorSettings& settings, const std::string& method,
                      const std::string& url, const std::string& json_body,
                      const fs::path& upload_file, std::string& error) {
    HttpOutcome outcome;
    error.clear();
    if (url.rfind("http://", 0) != 0 && url.rfind("https://", 0) != 0) {
        error = "coordinator URL must use http:// or https://";
        return outcome;
    }
    std::string token;
    if (!settings.token_env.empty()) {
        if (const char* value = std::getenv(settings.token_env.c_str())) token = value;
    }
    std::error_code ec;
    fs::create_directories(settings.temp_dir, ec);
    const unsigned long long id = http_counter.fetch_add(1, std::memory_order_relaxed);
    fs::path auth_conf;
    if (!token.empty()) {
        auth_conf = settings.temp_dir / ("coord-auth-" + std::to_string(process_id()) + "-" +
                                         std::to_string(id) + ".conf");
        if (!write_token_conf(auth_conf, token, error)) return outcome;
    }
    fs::path body_file = settings.temp_dir / ("coord-body-" + std::to_string(process_id()) + "-" +
                                              std::to_string(id) + ".json");
    fs::path response_file = settings.temp_dir / ("coord-response-" +
                                                  std::to_string(process_id()) + "-" +
                                                  std::to_string(id) + ".json");
    fs::path upload_path = upload_file;
    if (!json_body.empty()) {
        std::ofstream out(body_file, std::ios::binary | std::ios::trunc);
        if (!out) { error = "cannot write coordinator request temporary file"; return outcome; }
        out.write(json_body.data(), static_cast<std::streamsize>(json_body.size()));
        out.close();
        upload_path = body_file;
    }
    auto cleanup = [&]() {
        std::error_code ignored;
        if (!auth_conf.empty()) fs::remove(auth_conf, ignored);
        if (!body_file.empty()) fs::remove(body_file, ignored);
    };
    const int attempts = std::max(0, settings.retries) + 1;
    for (int attempt = 0; attempt < attempts; ++attempt) {
        std::string curl;
        if (!nift_find_executable("curl", curl)) curl = "curl";
        ProcessSpec spec;
        spec.program = curl;
        spec.cwd = settings.temp_dir;
        spec.args = {"--silent", "--show-error", "--max-redirs", "0", "--header", "Expect:",
                     "--connect-timeout", "5",
                     "--max-time", std::to_string(std::max(1, settings.timeout_seconds)),
                     "--write-out", "%{http_code}"};
        if (!auth_conf.empty()) {
            spec.args.push_back("--config");
            spec.args.push_back(auth_conf.string());
        }
        spec.args.push_back("--request");
        spec.args.push_back(method);
        if (method == "GET") {
            spec.args.insert(spec.args.end(), {"--output", response_file.string()});
        } else if (method == "PUT") {
            spec.args.insert(spec.args.end(), {"--output", response_file.string(),
                                               "--upload-file", upload_path.string(),
                                               "--header", "Content-Type: application/octet-stream"});
        } else {
            spec.args.insert(spec.args.end(), {"--output", response_file.string(),
                                               "--data-binary", "@" + upload_path.string(),
                                               "--header", "Content-Type: application/json"});
        }
        spec.args.push_back(url);
        const ProcessResult result = nift_run_process(spec, true, false, 1024 * 1024);
        long status = 0;
        try { status = std::stol(result.out); } catch (...) { status = 0; }
        const bool clean = result.launched && result.exit_code == 0 && status > 0;
        const bool http_error = result.launched && status >= 400 && status < 500;
        if (clean || http_error) {
            outcome.ok = clean;
            outcome.status = status;
            read_text(response_file, outcome.body);
            cleanup();
            std::error_code ignored;
            fs::remove(response_file, ignored);
            if (http_error && status != 404) {
                std::string detail = result.err;
                if (!token.empty()) {
                    std::size_t position = 0;
                    while ((position = detail.find(token, position)) != std::string::npos) {
                        detail.replace(position, token.size(), "[redacted]");
                        position += 10;
                    }
                }
                if (status == 401 || status == 403) error = "coordinator authentication failed (HTTP " + std::to_string(status) + ")";
                else error = outcome.body;
            }
            return outcome;
        }
        error = "coordinator transport failed";
        if (attempt + 1 < attempts)
            std::this_thread::sleep_for(std::chrono::milliseconds(50 * (attempt + 1)));
    }
    cleanup();
    std::error_code ignored;
    fs::remove(response_file, ignored);
    return outcome;
}

std::string tail_log(const fs::path& path, std::size_t limit = 64 * 1024) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return {};
    const auto size = fs::file_size(path);
    if (size > limit) in.seekg(static_cast<std::streamoff>(size - limit));
    std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    return text;
}

} // namespace

bool coordinator_submit_and_wait(const CoordinatorSettings& settings,
                                 const std::string& task_name,
                                 const std::string& cache_key,
                                 const std::string& command,
                                 const std::string& cwd,
                                 const std::string& platform,
                                 const std::map<std::string, std::string>& env,
                                 const std::string& env_mode,
                                 const std::vector<std::string>& output_patterns,
                                 int min_cpus,
                                 long long min_memory_mb,
                                 int task_timeout_seconds,
                                 DistributedJobResult& result,
                                 std::string& error,
                                 const std::function<bool()>& cancelled) {
    result = DistributedJobResult{};
    error.clear();
    std::string base = settings.url;
    while (!base.empty() && base.back() == '/') base.pop_back();
    const std::string project = settings.project.empty() ? "default" : settings.project;
    const std::string jobs_url = base + "/v1/projects/" + project + "/jobs";
    json::Document body = json::Document::make_object();
    body["key"] = cache_key;
    body["task"] = task_name;
    body["command"] = command;
    body["cwd"] = cwd;
    body["platform"] = platform;
    body["envMode"] = env_mode;
    body["minCpus"] = min_cpus > 0 ? min_cpus : 1;
    body["minMemoryMb"] = min_memory_mb > 0 ? static_cast<double>(min_memory_mb) : 0.0;
    body["timeoutSeconds"] = task_timeout_seconds;
    json::Document env_doc = json::Document::make_object();
    for (const auto& item : env) env_doc[item.first] = item.second;
    body["env"] = env_doc;
    json::Document outputs = json::Document::make_array();
    for (const auto& pattern : output_patterns) outputs.push_back(pattern);
    body["outputs"] = outputs;
    HttpOutcome submitted = http_call(settings, "POST", jobs_url, body.dump(), {}, error);
    if (!submitted.ok) {
        if (error.empty()) error = "cannot submit distributed job";
        return false;
    }
    json::Document job;
    if (!nift_json::parse(submitted.body, job, error) || !job.is_object() ||
        !job.has("id") || !job["id"].is_string()) {
        if (error.empty()) error = "invalid coordinator job response";
        return false;
    }
    const std::string job_id = job["id"].string;
    const std::string job_url = jobs_url + "/" + job_id;
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::seconds(std::max(1, settings.timeout_seconds));
    for (;;) {
        if (cancelled && cancelled()) {
            error = "cancelled";
            return false;
        }
        const std::string status = job.has("status") && job["status"].is_string()
            ? job["status"].string : "pending";
        if (status == "done" || status == "failed") {
            result.success = status == "done";
            if (job.has("exitCode") && job["exitCode"].is_number())
                result.exit_code = static_cast<int>(job["exitCode"].num);
            if (job.has("stdout") && job["stdout"].is_string()) result.stdout_log = job["stdout"].string;
            if (job.has("stderr") && job["stderr"].is_string()) result.stderr_log = job["stderr"].string;
            if (job.has("error") && job["error"].is_string()) result.error = job["error"].string;
            if (job.has("worker") && job["worker"].is_string()) result.worker = job["worker"].string;
            if (job.has("resultOutputs") && job["resultOutputs"].is_array()) {
                for (const auto& item : job["resultOutputs"].array) {
                    if (!item.is_object()) continue;
                    DistributedOutput entry;
                    if (item.has("path") && item["path"].is_string()) entry.path = item["path"].string;
                    if (item.has("type") && item["type"].is_string()) entry.type = item["type"].string;
                    if (item.has("size") && item["size"].is_number())
                        entry.size = static_cast<std::uint64_t>(item["size"].num);
                    if (item.has("sha256") && item["sha256"].is_string()) entry.sha256 = item["sha256"].string;
                    if (item.has("mode") && item["mode"].is_number())
                        entry.mode = static_cast<unsigned>(item["mode"].num);
                    if (item.has("link") && item["link"].is_string()) entry.link = item["link"].string;
                    if (item.has("linkDirectory") && item["linkDirectory"].is_bool())
                        entry.link_directory = item["linkDirectory"].boolean;
                    result.outputs.push_back(std::move(entry));
                }
            }
            return true;
        }
        if (std::chrono::steady_clock::now() >= deadline) {
            error = "timed out waiting for a distributed worker";
            return false;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(std::max(10, settings.poll_ms)));
        HttpOutcome polled = http_call(settings, "GET", job_url, {}, {}, error);
        if (!polled.ok) {
            if (error.empty()) error = "distributed job status request failed";
            return false;
        }
        if (!nift_json::parse(polled.body, job, error) || !job.is_object()) {
            if (error.empty()) error = "invalid coordinator status response";
            return false;
        }
    }
}

bool coordinator_download_artifact(const CoordinatorSettings& settings,
                                   const std::string& sha256,
                                   const fs::path& destination, std::string& error) {
    if (sha256.size() != 64) { error = "invalid artifact digest"; return false; }
    std::string base = settings.url;
    while (!base.empty() && base.back() == '/') base.pop_back();
    const std::string project = settings.project.empty() ? "default" : settings.project;
    const std::string url = base + "/v1/projects/" + project + "/artifacts/" + sha256;
    std::error_code ec;
    fs::create_directories(settings.temp_dir, ec);
    const fs::path temp = settings.temp_dir / ("artifact-" + sha256.substr(0, 16) + "-" +
                                              std::to_string(process_id()) + "-" +
                                              std::to_string(http_counter.fetch_add(1)) + ".bin");
    // Direct download with curl to destination temporary file.
    std::string token;
    if (!settings.token_env.empty())
        if (const char* value = std::getenv(settings.token_env.c_str())) token = value;
    fs::path auth_conf;
    if (!token.empty()) {
        auth_conf = settings.temp_dir / ("coord-auth-dl-" + std::to_string(process_id()) + "-" +
                                         std::to_string(http_counter.fetch_add(1)) + ".conf");
        if (!write_token_conf(auth_conf, token, error)) return false;
    }
    std::string curl;
    if (!nift_find_executable("curl", curl)) curl = "curl";
    ProcessSpec spec;
    spec.program = curl;
    spec.cwd = settings.temp_dir;
    spec.args = {"--silent", "--show-error", "--max-time", std::to_string(std::max(1, settings.timeout_seconds)),
                 "--write-out", "%{http_code}"};
    if (!auth_conf.empty()) {
        spec.args.push_back("--config");
        spec.args.push_back(auth_conf.string());
    }
    spec.args.insert(spec.args.end(), {"--request", "GET", "--output", temp.string(), url});
    const ProcessResult process = nift_run_process(spec, true, false, 1024 * 1024);
    if (!auth_conf.empty()) {
        std::error_code ignored;
        fs::remove(auth_conf, ignored);
    }
    long status = 0;
    try { status = std::stol(process.out); } catch (...) { status = 0; }
    if (!process.launched || process.exit_code != 0 || status != 200) {
        std::error_code ignored;
        fs::remove(temp, ignored);
        error = status == 401 || status == 403
            ? "coordinator authentication failed (HTTP " + std::to_string(status) + ")"
            : "coordinator artifact download failed (HTTP " + std::to_string(status) + ")";
        return false;
    }
    const auto verified = nift::crypto::sha256_file(temp);
    if (!verified.ok() || nift::crypto::sha256_hex(verified.digest) != sha256) {
        std::error_code ignored;
        fs::remove(temp, ignored);
        error = "coordinator artifact failed integrity verification: " + sha256;
        return false;
    }
    fs::create_directories(destination.parent_path(), ec);
    fs::rename(temp, destination, ec);
    if (ec) {
        std::error_code copy_ec;
        fs::copy_file(temp, destination, fs::copy_options::overwrite_existing, copy_ec);
        std::error_code ignored;
        fs::remove(temp, ignored);
        if (copy_ec) { error = "cannot install downloaded artifact"; return false; }
    }
    return true;
}

int run_worker_command(int argc, char** argv) {
    std::string coordinator;
    std::string token_env = "NIFT_COORDINATOR_TOKEN";
    std::string workdir;
    std::string worker_id;
    long long max_jobs = 0;
    long long poll_ms = 200;
    std::string platform_override;
    for (int i = 2; i < argc; ++i) {
        const std::string arg = argv[i];
        auto value = [&](const std::string& name, std::string& target) -> bool {
            if (arg == name) {
                if (i + 1 >= argc) { std::cerr << "error: " << name << " requires a value\n"; return false; }
                target = argv[++i];
                return true;
            }
            if (arg.rfind(name + "=", 0) == 0) { target = arg.substr(name.size() + 1); return true; }
            return true;
        };
        if (arg == "--help" || arg == "-h") {
            std::cout << "Usage: nift worker --coordinator URL --workdir PATH [--token-env VAR] "
                         "[--id ID] [--max-jobs N] [--poll-ms N] [--platform PLATFORM]\n";
            return 0;
        }
        if (arg == "--coordinator" || arg.rfind("--coordinator=", 0) == 0) {
            if (!value("--coordinator", coordinator)) return 1;
            continue;
        }
        if (arg == "--workdir" || arg.rfind("--workdir=", 0) == 0) {
            if (!value("--workdir", workdir)) return 1;
            continue;
        }
        if (arg == "--token-env" || arg.rfind("--token-env=", 0) == 0) {
            if (!value("--token-env", token_env)) return 1;
            continue;
        }
        if (arg == "--id" || arg.rfind("--id=", 0) == 0) {
            if (!value("--id", worker_id)) return 1;
            continue;
        }
        if (arg == "--platform" || arg.rfind("--platform=", 0) == 0) {
            if (!value("--platform", platform_override)) return 1;
            continue;
        }
        if (arg == "--max-jobs" || arg.rfind("--max-jobs=", 0) == 0) {
            std::string text;
            if (!value("--max-jobs", text) || text.empty()) return 1;
            try { max_jobs = std::stoll(text); } catch (...) { return 1; }
            continue;
        }
        if (arg == "--poll-ms" || arg.rfind("--poll-ms=", 0) == 0) {
            std::string text;
            if (!value("--poll-ms", text) || text.empty()) return 1;
            try { poll_ms = std::stoll(text); } catch (...) { return 1; }
            continue;
        }
        std::cerr << "error: unknown worker option '" << arg << "'\n";
        return 1;
    }
    if (coordinator.empty() || workdir.empty()) {
        std::cerr << "error: worker requires --coordinator URL and --workdir PATH\n";
        return 1;
    }
    const fs::path root = fs::absolute(workdir).lexically_normal();
    std::error_code ec;
    fs::create_directories(root / ".nift" / "tasks" / "tmp", ec);
    if (worker_id.empty()) {
        worker_id = "worker-" + std::to_string(process_id());
        char host[256] = {};
        if (::gethostname(host, sizeof(host) - 1) == 0) worker_id = std::string(host) + "-" + worker_id;
    }
    CoordinatorSettings settings;
    settings.url = coordinator;
    settings.token_env = token_env;
    settings.project = "default";
    settings.temp_dir = root / ".nift" / "tasks" / "tmp";
    settings.timeout_seconds = 30;
    const std::string platform = platform_override.empty() ? host_platform_signature() : platform_override;
    std::string base = coordinator;
    while (!base.empty() && base.back() == '/') base.pop_back();
    {
        json::Document body = json::Document::make_object();
        body["id"] = worker_id;
        body["platform"] = platform;
        body["cpus"] = static_cast<int>(std::thread::hardware_concurrency());
        long long memory_mb = 0;
#ifdef __linux__
        const long pages = sysconf(_SC_PHYS_PAGES);
        const long page_size = sysconf(_SC_PAGE_SIZE);
        if (pages > 0 && page_size > 0)
            memory_mb = static_cast<long long>(pages) * page_size / (1024LL * 1024LL);
#endif
        body["memoryMb"] = static_cast<double>(memory_mb);
        std::string error;
        HttpOutcome registered = http_call(settings, "POST", base + "/v1/workers/register",
                                           body.dump(), {}, error);
        if (!registered.ok) {
            std::cerr << "error: " << (error.empty() ? "worker registration failed" : error) << "\n";
            return 1;
        }
    }
    long long jobs_done = 0;
    for (;;) {
        const auto poll_start = std::chrono::steady_clock::now();
        std::string error;
        HttpOutcome polled = http_call(settings, "POST",
            base + "/v1/workers/" + worker_id + "/poll", "{}", {}, error);
        if (!polled.ok) {
            if (error.find("authentication") != std::string::npos) {
                std::cerr << "error: " << error << "\n";
                return 1;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(std::max(50LL, poll_ms)));
            continue;
        }
        json::Document poll_doc;
        if (!nift_json::parse(polled.body, poll_doc, error) || !poll_doc.is_object() ||
            !poll_doc.has("job")) {
            std::this_thread::sleep_for(std::chrono::milliseconds(std::max(50LL, poll_ms)));
            continue;
        }
        if (poll_doc["job"].is_null()) {
            if (max_jobs > 0 && jobs_done >= max_jobs) return 0;
            const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - poll_start).count();
            if (elapsed < poll_ms)
                std::this_thread::sleep_for(std::chrono::milliseconds(poll_ms - elapsed));
            continue;
        }
        const auto& job = poll_doc["job"];
        if (!job.is_object()) continue;
        double lease_seconds = 60.0;
        if (poll_doc.has("leaseSeconds") && poll_doc["leaseSeconds"].is_number())
            lease_seconds = poll_doc["leaseSeconds"].num;
        const std::string job_id = job.has("id") && job["id"].is_string() ? job["id"].string : "";
        const std::string project = job.has("project") && job["project"].is_string() ? job["project"].string : "default";
        const std::string lease = job.has("lease") && job["lease"].is_string() ? job["lease"].string : "";
        const std::string command = job.has("command") && job["command"].is_string() ? job["command"].string : "";
        const std::string job_cwd = job.has("cwd") && job["cwd"].is_string() ? job["cwd"].string : "";
        fs::path cwd = root;
        if (!job_cwd.empty()) {
            const fs::path relative_cwd(job_cwd);
            bool safe_cwd = !relative_cwd.is_absolute();
            for (const auto& part : relative_cwd)
                if (part == "..") safe_cwd = false;
            if (!safe_cwd) {
                std::cerr << "worker: rejected unsafe job cwd '" << job_cwd << "'\n";
                continue;
            }
            cwd = root / relative_cwd;
        }
        const fs::path log_dir = root / ".nift" / "tasks" / "tmp";
        fs::create_directories(log_dir, ec);
        const fs::path out_log = log_dir / ("worker-out-" + std::to_string(process_id()) + "-" +
                                           std::to_string(jobs_done));
        const fs::path err_log = log_dir / ("worker-err-" + std::to_string(process_id()) + "-" +
                                           std::to_string(jobs_done));
        ProcessSpec spec;
#ifdef _WIN32
        spec.program = "cmd.exe";
        spec.raw_command_line = "cmd.exe /D /S /C \"" + command + "\"";
#else
        spec.program = "/bin/sh";
        spec.args = {"-c", command};
#endif
        spec.cwd = cwd;
        if (job.has("env") && job["env"].is_object()) {
            for (const auto& item : job["env"].object)
                if (item.second.is_string()) spec.env[item.first] = item.second.string;
        }
        spec.stdout_path = out_log.string();
        spec.stderr_path = err_log.string();
        spec.own_process_group = true;
        std::atomic<bool> heartbeat_stop{false};
        std::atomic<bool> lease_lost{false};
        std::thread heartbeat_thread([&]() {
            const long long interval_ms = std::max(100LL, static_cast<long long>(lease_seconds * 1000.0 / 3.0));
            while (!heartbeat_stop.load()) {
                for (long long waited = 0; waited < interval_ms && !heartbeat_stop.load(); waited += 50)
                    std::this_thread::sleep_for(std::chrono::milliseconds(50));
                if (heartbeat_stop.load()) break;
                json::Document beat = json::Document::make_object();
                beat["project"] = project;
                beat["job"] = job_id;
                beat["lease"] = lease;
                std::string beat_error;
                HttpOutcome response = http_call(settings, "POST",
                    base + "/v1/workers/" + worker_id + "/heartbeat", beat.dump(), {}, beat_error);
                if (!response.ok) {
                    if (response.status == 403 || response.status == 404 || response.status == 409) {
                        lease_lost.store(true);
                        break;
                    }
                }
            }
        });
        const ProcessResult executed = nift_run_process(spec, false, false);
        const int exit_code = executed.launched ? executed.exit_code : 1;
        std::string stdout_text = tail_log(out_log);
        std::string stderr_text = tail_log(err_log);
        if (!executed.launched && !executed.error.empty()) stderr_text += executed.error + "\n";
        std::error_code remove_ec;
        fs::remove(out_log, remove_ec);
        remove_ec.clear();
        fs::remove(err_log, remove_ec);
        std::vector<OutputEntry> collected;
        std::string collect_error, skip_reason;
        std::uint64_t bytes_written = 0;
        bool outputs_ok = true;
        if (exit_code == 0 && job.has("outputs") && job["outputs"].is_array() &&
            !job["outputs"].array.empty()) {
            TaskDefinition task;
            task.name = job.has("task") && job["task"].is_string() ? job["task"].string : "task";
            for (const auto& pattern : job["outputs"].array) {
                if (!pattern.is_string()) continue;
                std::string normalized;
                if (!normalize_relative_pattern(pattern.string, normalized)) {
                    outputs_ok = false;
                    collect_error = "unsafe output pattern '" + pattern.string + "'";
                    break;
                }
                task.outputs.push_back(normalized);
            }
            const SnapshotStatus status = outputs_ok ? collect_outputs(
                root, task, nullptr, false, collected, bytes_written, collect_error,
                skip_reason, root / ".nift" / "task-cache") : SnapshotStatus::Unsafe;
            if (status != SnapshotStatus::Ok) {
                outputs_ok = false;
                stderr_text += "worker output collection failed: " +
                               (collect_error.empty() ? skip_reason : collect_error) + "\n";
            }
        }
        std::string complete_error;
        if (outputs_ok) {
            for (const auto& entry : collected) {
                if (entry.type != "file") continue;
                const fs::path source = root / entry.path;
                std::string upload_error;
                HttpOutcome uploaded = http_call(settings, "PUT",
                    base + "/v1/projects/" + project + "/artifacts/" + entry.sha256,
                    {}, source, upload_error);
                if (!uploaded.ok) {
                    outputs_ok = false;
                    complete_error = "artifact upload failed: " + upload_error;
                    break;
                }
            }
        }
        json::Document complete = json::Document::make_object();
        complete["worker"] = worker_id;
        complete["lease"] = lease;
        complete["exitCode"] = outputs_ok ? exit_code : 1;
        complete["stdout"] = stdout_text;
        complete["stderr"] = stderr_text;
        complete["error"] = outputs_ok ? "" : complete_error;
        json::Document result_outputs = json::Document::make_array();
        if (outputs_ok) {
            for (const auto& entry : collected) {
                json::Document item = json::Document::make_object();
                item["path"] = entry.path;
                item["type"] = entry.type;
                if (entry.type == "file") {
                    item["size"] = static_cast<double>(entry.size);
                    item["sha256"] = entry.sha256;
                    item["mode"] = static_cast<double>(entry.mode);
                } else if (entry.type == "symlink") {
                    item["link"] = entry.link_target;
                    item["linkDirectory"] = entry.link_directory;
                }
                result_outputs.push_back(item);
            }
        }
        complete["outputs"] = result_outputs;
        if (lease_lost.load()) {
            std::cerr << "worker: lease lost for job " << job_id << "; discarding result\n";
        } else {
            HttpOutcome completed = http_call(settings, "POST",
                base + "/v1/projects/" + project + "/jobs/" + job_id + "/complete",
                complete.dump(), {}, complete_error);
            if (!completed.ok) {
                std::cerr << "worker: completion failed: "
                          << (complete_error.empty() ? "unknown error" : complete_error) << "\n";
            }
        }
        heartbeat_stop.store(true);
        if (heartbeat_thread.joinable()) heartbeat_thread.join();
        ++jobs_done;
        if (max_jobs > 0 && jobs_done >= max_jobs) return 0;
    }
}

} // namespace nift::tasks
