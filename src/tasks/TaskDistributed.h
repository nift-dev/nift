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
                                 const std::function<bool()>& cancelled = {});

bool coordinator_download_artifact(const CoordinatorSettings& settings,
                                   const std::string& sha256,
                                   const std::filesystem::path& destination,
                                   std::string& error);

int run_worker_command(int argc, char** argv);

} // namespace nift::tasks
