#pragma once
#include <string>

namespace nift::tasks {

bool handles_task_command(const std::string& command);
int run_task_command(int argc, char** argv, const char* self_executable);
int run_named_task_cli(int argc, char** argv, const char* self_executable);
void print_task_help_entries();
bool initialise_tasks_only_project();

} // namespace nift::tasks
