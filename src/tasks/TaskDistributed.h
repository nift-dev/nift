#pragma once
#include "TaskCache.h"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace nift::tasks {

struct CoordinatorSettings {
    std::string url;
    std::string token_env = "NIFT_COORDINATOR_TOKEN";
    std::string project = "default";
    int timeout_seconds = 60;
    int poll_ms = 100;
    int retries = 2;
    std::filesystem::path temp_dir;
};

struct DistributedOutput {
    std::string path;
    std::string type = "file";
    std::uint64_t size = 0;
    std::string sha256;
    unsigned mode = 0;
    std::string link;
    bool link_directory = false;
};

struct DistributedJobResult {
    bool success = false;
    int exit_code = 0;
    std::string stdout_log;
    std::string stderr_log;
    std::string error;
    std::string worker;
    std::vector<DistributedOutput> outputs;
};

struct DistributedJobRequest {
    std::string task_name;
    std::string cache_key;
    std::string command;
    std::string cwd;
    std::string platform;
    std::map<std::string, std::string> env;
    std::string env_mode;
    std::vector<std::string> output_patterns;
    int min_cpus = 1;
    long long min_memory_mb = 0;
    std::map<std::string, long long> named_resources;
    std::vector<std::string> capabilities;
    int priority = 0;
    int critical_path = 0;
    int max_attempts = 3;
    std::string source_revision;
    std::string source_artifact;
    std::uint64_t source_size = 0;
    int task_timeout_seconds = 300;
};

std::string local_git_source_revision(const std::filesystem::path& root);

bool coordinator_upload_artifact(const CoordinatorSettings& settings,
                                 const std::string& sha256,
                                 const std::filesystem::path& source,
                                 std::string& error);

bool coordinator_submit_and_wait(const CoordinatorSettings& settings,
                                 const DistributedJobRequest& request,
                                 DistributedJobResult& result,
                                 std::string& error,
                                 const std::function<bool()>& cancelled = {});

bool coordinator_download_artifact(const CoordinatorSettings& settings,
                                   const std::string& sha256,
                                   const std::filesystem::path& destination,
                                   std::string& error);

int run_worker_command(int argc, char** argv);

} // namespace nift::tasks
