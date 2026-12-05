#include "rt/natives/host_process.h"
#include "rt/natives/host_process_internal.h"

#include "Proc.h"
#include "ReadLimit.h"
#include "rt/aggregate.h"
#include "rt/atom.h"
#include "rt/build.h"
#include "rt/handles/native_access.h"
#include "rt/host/process_call.h"
#include "rt/host/process_handles.h"
#include "rt/heap_account.h"
#include "rt/natives/host_util.h"
#include "rt/string.h"
#include "rt/task_state.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <functional>
#include <memory>
#include <vector>

namespace nift::rt::natives {
namespace process_detail {
using host::CommandResource;
using host::ProcessGroup;
using host::ProcessResult;
using host::SpawnRequest;
using host::SpawnStage;

bool process_scalar(const Value& value) {
    return !value.is(Kind::Null) && renderable_scalar(value);
}

// Snapshot array operands before evaluating the next operand. Legacy turns
// each operand into argv strings at this point, even if later code edits it.
Status prepare_argument(const Context& context, const Value& value, bool spread, bool command,
                        Value& out, std::string& error) {
    const char* scalar_error = command ? "cmd: arguments must be scalar" : "run: arguments must be scalar";
    if (!value.is(Kind::Array)) {
        if (spread) return fail(error, "run: spread argument must be an array");
        if (!process_scalar(value)) return fail(error, scalar_error);
        out = value;
        return Status::Ok;
    }
    const auto& items = array_items(value);
    for (const Value& item : items)
        if (!process_scalar(item)) return fail(error, scalar_error);
    if (!reserve_result(context, size_add(sizeof(Value), size_mul(items.size(), sizeof(Value)))))
        return Status::Memory;
    ArrayBuilder copy(items.size());
    for (const Value& item : items) copy.push(item);
    out = copy.finish();
    return Status::Ok;
}

Status redirect_path(const Context& context, std::string_view builtin, std::string_view spelling,
                     std::string& target, std::string& error) {
    if (spelling.empty()) return Status::Ok;
    if (spelling.find('\0') != std::string_view::npos)
        return fail(error, std::string(builtin) + ": expected a path");
    host::PathPolicy policy;
    if (context.host.paths) policy = *context.host.paths;
    policy.standalone = false;  // command redirection uses its literal path
    host::Resolved resolved;
    host::HostError rejection;
    const auto status = host::resolve_path(policy, spelling, "run", resolved, rejection, host::PathSemantics::Os);
    if (status != host::HostStatus::Ok) {
        if (context.host.error_code) *context.host.error_code = rejection.code;
        error = rejection.message;
        return host_status(status);
    }
    if (builtin != "stdin" && context.host.write_guard != nullptr) {  // rt-lint: allow-string-compare cold
        std::string reason;
        if (!context.host.write_guard->check(std::string(builtin), resolved.for_open(), false, reason)) {
            error = std::move(reason);
            if (context.host.error_code) *context.host.error_code = "runtime.invalid_operation";
            return Status::Error;
        }
    }
    target = resolved.for_open().u8string();
    return Status::Ok;
}

// Append one scalar or every element of an array, rendering to argv strings.
Status append_argv(const Context& context, const Value& value, bool command, std::vector<std::string>& out,
                   std::string& error) {
    (void)context;
    const char* scalar_error = command ? "cmd: arguments must be scalar" : "run: arguments must be scalar";
    const auto append = [&](const Value& item) -> Status {
        if (!process_scalar(item)) return fail(error, scalar_error);
        if (item.is(Kind::String) && string_view_of(item).find('\0') != std::string_view::npos)
            return fail(error, command ? "cmd: argument contains a NUL byte" : "run: argument contains a NUL byte");
        std::string rendered;
        append_scalar(item, rendered);
        out.push_back(std::move(rendered));
        return Status::Ok;
    };
    if (value.is(Kind::Array)) {
        for (const Value& item : array_items(value)) {
            const auto status = append(item);
            if (status != Status::Ok) return status;
        }
        return Status::Ok;
    }
    return append(value);
}

Status collect_argv(const Context& context, const Value* args, std::uint32_t argc, bool command,
                    std::vector<std::string>& out, std::string& error) {
    for (std::uint32_t k = 0; k < argc; ++k) {
        const auto status = append_argv(context, args[k], command, out, error);
        if (status != Status::Ok) return status;
    }
    return Status::Ok;
}

Status map_handle(HandleStatus status) {
    switch (handle_error_class(status)) {
        case HandleErrorClass::Recoverable: return Status::Recoverable;
        case HandleErrorClass::Limit: return Status::Limit;
        case HandleErrorClass::Error: return Status::Error;
        default: return Status::Internal;
    }
}

Status command_resource(const Context& context, const Value* args, std::uint32_t argc, std::string_view builtin,
                        std::shared_ptr<CommandResource>& out, std::string& error) {
    if (argc == 0) { error = std::string(builtin) + ": handle expected"; return Status::Error; }
    const HandleStatus status = handles::native_handle_arg<CommandResource>(
        context.handles, builtin, args[0], HandleKind::Command, out, error);
    if (status != HandleStatus::Ok) {
        if (context.host.error_code) *context.host.error_code = handle_status_code(status);
        return map_handle(status);
    }
    return Status::Ok;
}

std::uint64_t capture_limit_for(const Context& context, const SpawnRequest& request, std::uint64_t read_limit,
                                std::uint64_t& argv_bytes) {
    argv_bytes = 0;
    for (const auto& stage : request.stages) {
        argv_bytes = size_add(argv_bytes, stage.program.size());
        for (const auto& arg : stage.args) argv_bytes = size_add(argv_bytes, arg.size());
    }
    argv_bytes = size_add(argv_bytes, size_mul(argv_bytes, 3));
    auto limit = read_limit;
    if (context.heap_limit != Context::kNoHeapLimit) {
        const auto used = size_add(live_heap_bytes(), size_mul(argv_bytes, 4));
        if (used >= context.heap_limit || context.heap_limit - used < 4) return 0;
        limit = std::min<std::uint64_t>(limit, (context.heap_limit - used) / 4);
    }
    return limit;
}

Status build_report(const Context& context, const ProcessResult& result, const std::string& display_program,
                    std::uint64_t read_limit, Value& out, std::string& error) {
    if (!result.capture_limit_exceeded.empty()) {
        error = readlimit::exceeded_message("run", "captured " + result.capture_limit_exceeded + " of " +
                                                display_program, read_limit);
        return Status::Limit;
    }
    if (!reserve_result(context, size_add(size_add(result.out.size(), result.err.size()), result.error.size())))
        return Status::Memory;
    build::Object report;
    report.set(atom("exit_code"), Value::integer(result.exit_code));
    report.set(atom("stdout"), make_string(result.out));
    report.set(atom("stderr"), make_string(result.err));
    report.set(atom("launched"), Value::boolean(result.launched));
    if (!result.error.empty()) report.set(atom("error"), make_string(result.error));
    if (result.stages.size() > 1) {
        if (!reserve_result(context, size_mul(result.stages.size(), 4 * sizeof(Value)))) return Status::Memory;
        ArrayBuilder stages(result.stages.size());
        for (const auto& stage : result.stages) {
            build::Object entry;
            entry.set(atom("launched"), Value::boolean(stage.launched));
            entry.set(atom("exit_code"), Value::integer(stage.exit_code));
            if (!stage.error.empty()) entry.set(atom("error"), make_string(stage.error));
            stages.push(std::move(entry).publish());
        }
        report.set(atom("stages"), stages.finish());
    }
    out = std::move(report).publish();
    return Status::Ok;
}

#ifdef _WIN32
Status launch(const Context& context, SpawnRequest request, std::uint64_t limit, bool legacy, ProcessResult& result,
              std::string& error) {
    (void)legacy;
    if (request.stages.empty()) return fail(error, "run: empty pipeline");
    std::vector<ProcessSpec> specs;
    for (const auto& stage : request.stages) {
        ProcessSpec spec;
        spec.program = stage.program;
        spec.args = stage.args;
        if (!stage.cwd.empty()) spec.cwd = std::filesystem::u8path(stage.cwd);
        for (const auto& kv : stage.env) spec.env[kv.first] = kv.second;
        spec.stdin_path = stage.stdin_path;
        spec.stdout_path = stage.stdout_path;
        spec.append_stdout = stage.stdout_append;
        spec.stderr_path = stage.stderr_path;
        spec.append_stderr = stage.stderr_append;
        spec.merge_stderr = stage.stderr_to_stdout;
        specs.push_back(std::move(spec));
    }
    std::string resolved;
    if (!nift_find_executable(specs.front().program, resolved)) {
        result.exit_code = 127;
        result.launched = false;
        result.error = "executable not found: " + specs.front().program;
        return Status::Ok;
    }
    std::string extension = std::filesystem::u8path(resolved).extension().u8string();
    for (char& c : extension) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (extension != ".exe" && extension != ".com")  // rt-lint: allow-string-compare host launch policy
        return fail(error, "run: expected a native Windows executable");
    auto policy = context.host;
    policy.trace = nullptr;  // the Windows launcher emits the existing spawn trace
    host::HostCall call(policy, host::HostOp::Spawn, "run");
    std::vector<std::string> argv{specs.front().program};
    argv.insert(argv.end(), specs.front().args.begin(), specs.front().args.end());
    std::error_code ec;
    call.set_spawn(argv, specs.front().cwd.generic_string(), std::filesystem::current_path(ec).generic_string());
    if (call.begin() != host::HostStatus::Ok) return fail_host(call, call.status(), call.error(), error);
    specs.front().program = std::filesystem::absolute(std::filesystem::u8path(resolved)).u8string();
    const auto legacy_result = nift_run_pipeline(specs, true, false, limit);
    result.exit_code = legacy_result.exit_code;
    result.launched = legacy_result.launched;
    result.error = legacy_result.error;
    result.out = legacy_result.out;
    result.err = legacy_result.err;
    result.capture_limit_exceeded = legacy_result.capture_limit_exceeded;
    for (const auto& stage : legacy_result.stages) {
        host::StageResult converted;
        converted.launched = stage.launched;
        converted.exit_code = stage.exit_code;
        converted.error = stage.error;
        result.stages.push_back(std::move(converted));
    }
    return finish_host(call, result.launched ? "launched" : "launch_failed", host::Observation{}, error);
}
#else
Status wait_cancellable(const Context& context, ProcessGroup& group) {
    if (!context.task_state) {
        group.wait();
        return Status::Ok;
    }
    const auto step = std::chrono::milliseconds(5);
    while (!group.finished()) {
        if (task_state_take_cancelled(context.task_state)) {
            group.cancel(host::CancelScope::Pipeline, host::CancelReason::Explicit);
            group.wait();
            if (context.host.error_code) *context.host.error_code = "runtime.cancelled";
            return Status::Recoverable;
        }
        group.pump(host::Clock::now() + step);
    }
    group.wait();
    return Status::Ok;
}

Status launch(const Context& context, SpawnRequest request, std::uint64_t limit, bool legacy, ProcessResult& result,
              std::string& error) {
    // Entry-script run() keeps legacy's historical process semantics (the same
    // exception ParserHost::run_host_pipeline applies). First-class cmd() uses
    // the Host safety defaults, so its pipeline gets its own process group and
    // dies with Nift (an intentional Runtime 2.0 correction of legacy).
    request.terminal = legacy ? host::TerminalPolicy::Auto : host::TerminalPolicy::Never;
    request.capture_limit = limit;
    request.die_with_parent = !legacy;
    request.own_group = !legacy;
    request.exec_report_optional = legacy;
    for (auto& stage : request.stages) stage.allow_enoexec_shell = legacy;
    host::HostStatus status;
    host::HostError failure;
    auto group = host::start_traced(context.host, std::move(request), status, failure, true);
    if (!group) {
        error = failure.message;
        return host_status(status);
    }
    const Status wait_status = wait_cancellable(context, *group);
    const auto& completed = group->wait();
    result = completed;
    if (wait_status != Status::Ok) {
        error = "run: cancelled";
        return wait_status;
    }
    return Status::Ok;
}
#endif

Status run_request(const Context& context, SpawnRequest request, bool legacy, Value& out, std::string& error) {
    if (request.stages.empty()) return fail(error, "run: expected executable and optional arguments");
    if (std::getenv("NIFT_NO_PROCESS")) return fail(error, "run: external process execution disabled");
    const auto setting = readlimit::current();
    if (!setting.valid) return fail(error, readlimit::invalid_message("run", setting));
    std::uint64_t argv_bytes = 0;
    auto capture_limit = capture_limit_for(context, request, setting.bytes, argv_bytes);
    if (capture_limit == 0 && context.heap_limit != Context::kNoHeapLimit) return Status::Memory;
    const std::string display_program = request.stages.back().program;
    ProcessResult result;
    const auto status = launch(context, std::move(request), capture_limit, legacy, result, error);
    if (status != Status::Ok) return status;
    if (!result.capture_limit_exceeded.empty() && capture_limit < setting.bytes) return Status::Memory;
    return build_report(context, result, display_program, setting.bytes, out, error);
}

Status run_argv(const Context& context, bool redirect, bool legacy, const Value* args, std::uint32_t argc,
                Value& out, std::string& error) {
    if (argc < (redirect ? 2u : 1u)) return fail(error, "run: expected executable and optional arguments");
    std::string redirect_spelling;
    if (redirect) {
        if (!args[argc - 1].is(Kind::String)) return fail(error, "stdout: expected string");
        redirect_spelling.assign(string_view_of(args[argc - 1]));
        --argc;
    }
    if (std::getenv("NIFT_NO_PROCESS")) return fail(error, "run: external process execution disabled");
    std::vector<std::string> values;
    const auto collected = collect_argv(context, args, argc, false, values, error);
    if (collected != Status::Ok) return collected;
    if (values.empty()) return fail(error, "run: expected executable and optional arguments");
    SpawnRequest request;
    request.mode = host::OutputMode::FileCapture;
    request.stdin_mode = host::StdinMode::Inherit;
    request.builtin = "run";
    SpawnStage stage;
    stage.program = std::move(values.front());
    stage.args.assign(std::make_move_iterator(values.begin() + 1), std::make_move_iterator(values.end()));
    if (redirect) {
        const auto status = redirect_path(context, "stdout", redirect_spelling, stage.stdout_path, error);
        if (status != Status::Ok) return status;
    }
    request.stages.push_back(std::move(stage));
    return run_request(context, std::move(request), legacy, out, error);
}

} // namespace process_detail

using namespace process_detail;

Status process_check(const Context& context, const Value*, std::uint32_t argc, Value& out, std::string& error) {
    if (argc != 0) return Status::Internal;
    (void)context;
    if (std::getenv("NIFT_NO_PROCESS")) return fail(error, "run: external process execution disabled");
    out = Value::null();
    return Status::Ok;
}

Status process_argument(const Context& context, const Value* args, std::uint32_t argc, Value& out, std::string& error) {
    return argc == 1 || argc == 2 ? prepare_argument(context, args[0], false, argc == 2, out, error)
                                  : Status::Internal;
}

Status process_spread(const Context& context, const Value* args, std::uint32_t argc, Value& out, std::string& error) {
    return argc == 1 || argc == 2 ? prepare_argument(context, args[0], true, argc == 2, out, error)
                                  : Status::Internal;
}

Status process_run(const Context& context, const Value* args, std::uint32_t argc, Value& out, std::string& error) {
    return run_argv(context, false, context.process_legacy, args, argc, out, error);
}

Status process_run_stdout(const Context& context, const Value* args, std::uint32_t argc, Value& out,
                          std::string& error) {
    return run_argv(context, true, context.process_legacy, args, argc, out, error);
}

} // namespace nift::rt::natives
