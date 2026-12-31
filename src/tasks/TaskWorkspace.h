#pragma once
#include "TaskDefinition.h"
#include "../Types.h"

#include <filesystem>
#include <string>
#include <vector>

namespace nift::tasks {

struct AffectedFilesOptions {
    std::string base;
    std::string head;
    bool staged = false;
    bool unstaged = false;
    std::string changed_files_path;
};

bool expand_workspace_tasks(const std::filesystem::path& root, ::Config& config,
                            std::string& error);
bool expand_dynamic_tasks(const std::filesystem::path& root, ::Config& config,
                          std::string& error);

bool collect_affected_changed_files(const std::filesystem::path& root,
                                    const AffectedFilesOptions& options,
                                    std::vector<std::string>& changed,
                                    std::string& error);

bool task_matches_changed_file(const TaskDefinition& task, const std::string& changed);
bool changed_file_is_workspace_global(const ::Config& config, const std::string& changed);

} // namespace nift::tasks
