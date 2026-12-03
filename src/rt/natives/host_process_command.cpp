#include "rt/natives/host_process_command.h"
#include "rt/natives/host_process_internal.h"

#include "rt/handles/native_access.h"
#include "rt/host/process_handles.h"
#include "rt/natives/host_util.h"
#include "rt/string.h"

#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace nift::rt::natives {
namespace process_detail {
using host::CommandResource;
using host::SpawnRequest;
using host::SpawnStage;

Status command_mutate(const Context& context, const Value* args, std::uint32_t argc, std::string_view builtin,
                      const std::function<void(CommandResource&)>& mutate, Value& out, std::string& error) {
    std::shared_ptr<CommandResource> command;
    const auto status = command_resource(context, args, argc, builtin, command, error);
    if (status != Status::Ok) return status;
    {
        std::lock_guard<std::mutex> lock(command->mutex);
        mutate(*command);
    }
    out = args[0];
    return Status::Ok;
}

Status command_path_arg(const Value& value, std::string_view builtin, std::string& out, std::string& error) {
    if (!value.is(Kind::String)) return fail(error, std::string(builtin) + ": expected string path");
    out.assign(string_view_of(value));
    if (out.find('\0') != std::string::npos) return fail(error, std::string(builtin) + ": expected a path");
    return Status::Ok;
}

Status command_mode_arg(const Value& value, std::string_view builtin, bool& append, std::string& error) {
    if (!value.is(Kind::String)) return fail(error, std::string(builtin) + ": expected string mode");
    const auto mode = string_view_of(value);
    if (mode == "append") { append = true; return Status::Ok; }  // rt-lint: allow-string-compare cold path
    // Legacy treats any other spelling as truncate (the historical contract).
    append = false;
    return Status::Ok;
}

} // namespace process_detail

using namespace process_detail;

Status process_cmd(const Context& context, const Value* args, std::uint32_t argc, Value& out, std::string& error) {
    std::vector<std::string> values;
    const auto collected = collect_argv(context, args, argc, true, values, error);
    if (collected != Status::Ok) return collected;
    if (values.empty()) return fail(error, "cmd: expected executable and optional arguments");
    auto command = std::make_shared<CommandResource>();
    SpawnStage stage;
    stage.program = std::move(values.front());
    stage.args.assign(std::make_move_iterator(values.begin() + 1), std::make_move_iterator(values.end()));
    command->stages.push_back(std::move(stage));
    if (!context.handles.table) {
        error = "cmd: no handle table";
        return Status::Internal;
    }
    const HandleStatus status = host::create_command_handle(*context.handles.table, context.handles.context,
                                                            std::move(command), out);
    if (status != HandleStatus::Ok) {
        if (context.host.error_code) *context.host.error_code = handle_status_code(status);
        describe_handle_failure(status, "cmd", HandleKind::Command, out, context.handles.table, error);
        return map_handle(status);
    }
    return Status::Ok;
}

Status process_cmd_arg(const Context& context, const Value* args, std::uint32_t argc, Value& out,
                       std::string& error) {
    if (argc != 2) return Status::Internal;
    std::vector<std::string> values;
    const auto collected = append_argv(context, args[1], true, values, error);
    if (collected != Status::Ok) return collected;
    return command_mutate(context, args, argc, "arg", [&](CommandResource& command) {
        command.stages.back().args.insert(command.stages.back().args.end(),
                                          std::make_move_iterator(values.begin()),
                                          std::make_move_iterator(values.end()));
    }, out, error);
}

Status process_cmd_spread(const Context& context, const Value* args, std::uint32_t argc, Value& out,
                          std::string& error) {
    if (argc != 2) return Status::Internal;
    if (!args[1].is(Kind::Array)) return fail(error, "spread: expected an array");
    std::vector<std::string> values;
    const auto collected = append_argv(context, args[1], true, values, error);
    if (collected != Status::Ok) return collected;
    return command_mutate(context, args, argc, "spread", [&](CommandResource& command) {
        command.stages.back().args.insert(command.stages.back().args.end(),
                                          std::make_move_iterator(values.begin()),
                                          std::make_move_iterator(values.end()));
    }, out, error);
}

Status process_cmd_cwd(const Context& context, const Value* args, std::uint32_t argc, Value& out,
                       std::string& error) {
    if (argc != 2) return Status::Internal;
    std::string cwd;
    const auto status = command_path_arg(args[1], "cwd", cwd, error);
    if (status != Status::Ok) return status;
    return command_mutate(context, args, argc, "cwd", [&](CommandResource& command) {
        command.cwd = std::move(cwd);
    }, out, error);
}

Status process_cmd_env(const Context& context, const Value* args, std::uint32_t argc, Value& out,
                       std::string& error) {
    if (argc != 3) return Status::Internal;
    if (!args[1].is(Kind::String) || !args[2].is(Kind::String))
        return fail(error, "env: expected name and value");
    std::string name(string_view_of(args[1])), value(string_view_of(args[2]));
    if (name.find('\0') != std::string::npos || name.find('=') != std::string::npos)
        return fail(error, "env: invalid name");
    return command_mutate(context, args, argc, "env", [&](CommandResource& command) {
        command.env.emplace_back(std::move(name), std::move(value));
    }, out, error);
}

Status process_cmd_stdin(const Context& context, const Value* args, std::uint32_t argc, Value& out,
                         std::string& error) {
    if (argc != 2) return Status::Internal;
    std::string path;
    const auto status = command_path_arg(args[1], "stdin", path, error);
    if (status != Status::Ok) return status;
    return command_mutate(context, args, argc, "stdin", [&](CommandResource& command) {
        command.stdin_path = std::move(path);
        command.stdin_is_text = false;
        command.stdin_text.clear();
    }, out, error);
}

Status process_cmd_stdin_text(const Context& context, const Value* args, std::uint32_t argc, Value& out,
                              std::string& error) {
    if (argc != 2) return Status::Internal;
    if (!args[1].is(Kind::String)) return fail(error, "stdin_text: expected string");
    std::string text(string_view_of(args[1]));
    return command_mutate(context, args, argc, "stdin_text", [&](CommandResource& command) {
        command.stdin_is_text = true;
        command.stdin_text = std::move(text);
        command.stdin_path.clear();
    }, out, error);
}

Status process_cmd_stdout(const Context& context, const Value* args, std::uint32_t argc, Value& out,
                          std::string& error) {
    if (argc != 2 && argc != 3) return Status::Internal;
    std::string path;
    auto status = command_path_arg(args[1], "stdout", path, error);
    if (status != Status::Ok) return status;
    bool append = false;
    if (argc == 3 && (status = command_mode_arg(args[2], "stdout", append, error)) != Status::Ok) return status;
    return command_mutate(context, args, argc, "stdout", [&](CommandResource& command) {
        command.stdout_path = std::move(path);
        command.stdout_append = append;
    }, out, error);
}

Status process_cmd_stderr(const Context& context, const Value* args, std::uint32_t argc, Value& out,
                          std::string& error) {
    if (argc != 2 && argc != 3) return Status::Internal;
    std::string path;
    auto status = command_path_arg(args[1], "stderr", path, error);
    if (status != Status::Ok) return status;
    bool append = false;
    if (argc == 3 && (status = command_mode_arg(args[2], "stderr", append, error)) != Status::Ok) return status;
    return command_mutate(context, args, argc, "stderr", [&](CommandResource& command) {
        command.stderr_path = std::move(path);
        command.stderr_append = append;
    }, out, error);
}

Status process_cmd_stderr_to_stdout(const Context& context, const Value* args, std::uint32_t argc, Value& out,
                                    std::string& error) {
    if (argc != 1 && argc != 2) return Status::Internal;
    bool enabled = true;
    if (argc == 2) {
        if (!args[1].is(Kind::Bool)) return fail(error, "stderr_to_stdout: expected bool");
        enabled = args[1].as_bool();
    }
    return command_mutate(context, args, argc, "stderr_to_stdout", [&](CommandResource& command) {
        command.stderr_to_stdout = enabled;
    }, out, error);
}

Status process_cmd_pipe(const Context& context, const Value* args, std::uint32_t argc, Value& out,
                        std::string& error) {
    if (argc != 2) return Status::Internal;
    std::shared_ptr<CommandResource> source;
    const auto status = command_resource(context, &args[1], 1, "pipe", source, error);
    if (status != Status::Ok) return status;
    std::vector<SpawnStage> appended;
    {
        std::lock_guard<std::mutex> lock(source->mutex);
        appended = source->stages;
    }
    return command_mutate(context, args, argc, "pipe", [&](CommandResource& command) {
        command.stages.insert(command.stages.end(), std::make_move_iterator(appended.begin()),
                              std::make_move_iterator(appended.end()));
    }, out, error);
}

Status process_cmd_run(const Context& context, const Value* args, std::uint32_t argc, Value& out,
                       std::string& error) {
    if (argc != 1) return Status::Internal;
    std::shared_ptr<CommandResource> command;
    const auto status = command_resource(context, args, argc, "run", command, error);
    if (status != Status::Ok) return status;
    // NIFT_NO_PROCESS short-circuits before any redirection path is resolved.
    if (std::getenv("NIFT_NO_PROCESS")) return fail(error, "run: external process execution disabled");
    std::vector<SpawnStage> stages;
    std::string cwd, stdin_path, stdin_text, stdout_path, stderr_path;
    std::vector<std::pair<std::string, std::string>> env;
    bool stdin_is_text = false, stdout_append = false, stderr_append = false, stderr_to_stdout = false;
    {
        std::lock_guard<std::mutex> lock(command->mutex);
        stages = command->stages;
        cwd = command->cwd;
        env = command->env;
        stdin_path = command->stdin_path;
        stdin_is_text = command->stdin_is_text;
        stdin_text = command->stdin_text;
        stdout_path = command->stdout_path;
        stdout_append = command->stdout_append;
        stderr_path = command->stderr_path;
        stderr_append = command->stderr_append;
        stderr_to_stdout = command->stderr_to_stdout;
    }
    if (stages.empty()) return fail(error, "run: expected executable and optional arguments");
    SpawnRequest request;
    request.mode = host::OutputMode::FileCapture;
    request.stdin_mode = stdin_is_text ? host::StdinMode::Text : host::StdinMode::Inherit;
    request.stdin_text = std::move(stdin_text);
    request.builtin = "run";
    for (std::size_t i = 0; i < stages.size(); ++i) {
        SpawnStage stage = std::move(stages[i]);
        stage.cwd = cwd;
        stage.env = env;
        stage.stdout_path.clear();
        stage.stderr_path.clear();
        stage.stderr_to_stdout = stderr_to_stdout;
        if (i == 0 && !stdin_is_text) stage.stdin_path = stdin_path;
        if (i + 1 == stages.size()) {
            stage.stdout_path = stdout_path;
            stage.stdout_append = stdout_append;
            stage.stderr_path = stderr_path;
            stage.stderr_append = stderr_append;
        }
        request.stages.push_back(std::move(stage));
    }
    if (!stdin_is_text) {
        auto resolved = redirect_path(context, "stdin", request.stages.front().stdin_path,
                                      request.stages.front().stdin_path, error);
        if (resolved != Status::Ok) return resolved;
    }
    auto resolve_last = [&](std::string& target, std::string_view builtin) -> Status {
        std::string resolved_target;
        const auto result = redirect_path(context, builtin, target, resolved_target, error);
        if (result != Status::Ok) return result;
        target = std::move(resolved_target);
        return Status::Ok;
    };
    auto status_out = resolve_last(request.stages.back().stdout_path, "stdout");
    if (status_out != Status::Ok) return status_out;
    auto status_err = resolve_last(request.stages.back().stderr_path, "stderr");
    if (status_err != Status::Ok) return status_err;
    return run_request(context, std::move(request), false, out, error);
}
} // namespace nift::rt::natives
