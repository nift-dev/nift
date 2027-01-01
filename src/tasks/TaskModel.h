#pragma once
#include "TaskDefinition.h"
#include "Json.h"

#include <cmath>
#include <limits>
#include <set>
#include <regex>
#include <string>

struct Config;

namespace nift::tasks {

bool parse_task_table(const json::Document& table,
                             std::map<std::string, TaskDefinition>& tasks,
                             std::string& error);

namespace detail {
bool parse_project_task_config(const json::Document& document, const json::Document& value,
                               ::Config& config, std::string& error);
bool contains_nul(const std::string& value);
bool has_command_word(const std::string& command);
bool read_string(const json::Document& d, const std::string& context,
                        const std::string& key, std::string& out, std::string& error);
bool read_string_array(const json::Document& d, const std::string& context,
                              const std::string& key, std::vector<std::string>& out,
                              std::string& error, bool allow_empty = false);
bool read_bool(const json::Document& d, const std::string& context,
                      const std::string& key, bool& out, std::string& error);
bool read_integer(const json::Document& value, long long minimum, long long maximum,
                         long long& out);
bool parse_pattern_list(const json::Document& d, const std::string& context,
                               const std::string& key, std::vector<std::string>& out,
                               std::string& error, bool outputs);
bool parse_task_definition(const std::string& name, const json::Document& value,
                                  TaskDefinition& task, std::string& error);
bool parse_string_table(const json::Document* table, const std::string& label,
                               std::map<std::string, std::vector<std::string>>& sets,
                               std::string& error);
bool expand_pattern_sets(std::map<std::string, std::vector<std::string>>& sets,
                                const std::string& label, std::string& error);
bool resolve_task_pattern_sets(std::map<std::string, TaskDefinition>& tasks,
                                      const std::map<std::string, std::vector<std::string>>& input_sets,
                                      const std::map<std::string, std::vector<std::string>>& output_sets,
                                      std::string& error);
bool parse_toolchains(const json::Document* table,
                             std::map<std::string, ToolchainDefinition>& out,
                             std::string& error);
bool parse_external_inputs(const json::Document* table,
                                  std::map<std::string, ExternalInputDefinition>& out,
                                  std::string& error);
bool parse_resource_capacities(const json::Document* table,
                                      std::map<std::string, long long>& out,
                                      std::string& error);
bool parse_workspace_config(const json::Document* value, WorkspaceConfig& workspace,
                                   std::string& error);
} // namespace detail

} // namespace nift::tasks
