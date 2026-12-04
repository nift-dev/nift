// CP16 VM host built-ins: whole-file reads and metadata.
// rt-lint: cold-file host I/O
#include "rt/natives/host_fs_read.h"

#include "rt/natives/host_fs_internal.h"
#include "rt/build.h"
#include "rt/natives/json_methods.h"
#include "rt/read_value_eval.h"
#include "ParserParameterEscaping.h"

namespace nift::rt::natives {
using namespace host_fs_detail;

namespace {

enum class ReadMode { Text, Bytes, Cat, JsonText };

Status read_source(const Context& context, const Value* args, std::uint32_t argc, Value& out, std::string& error,
                   std::string_view name, ReadMode mode) {
    const bool json_source = mode == ReadMode::JsonText;
    const auto op = json_source ? host::HostOp::Inject :
                    mode == ReadMode::Bytes ? host::HostOp::ReadBytes : host::HostOp::Read;
    HostCall call(context.host, op, name);
    if (resolve_arg(context, call, args, argc, 0, name, error) != Status::Ok) return Status::Error;
    if (call.begin() != host::HostStatus::Ok) return fail_host(call, call.status(), call.error(), error);
    std::error_code regular_error;
    if (json_source) {
        const auto setting = nift::readlimit::current();
        if (!setting.valid)
            return read_failure(call, ReadOutcome::InvalidLimit, name,
                                nift::readlimit::invalid_message("inject", setting), error);
        if (!fs::is_regular_file(call.target().path, regular_error))  // follow symlinks, like open/legacy
            return fail_host(call, host::HostStatus::Fatal,
                             host_error("runtime.invalid_operation", "inject: source is not readable"), error);
    }
    if (fs::is_directory(call.target().path)) {
        return fail_host(call, host::HostStatus::Fatal,
                         host_error("runtime.invalid_operation", std::string(name) + ": path is a directory"), error);
    }
    std::string data;
    if (std_stream_target(call.target().path)) context.publish_output();  // a read of our own output (D-073 #3)
#if !defined(NIFT_HOST_MUTANT) || NIFT_HOST_MUTANT != 6
    std::error_code size_error;
    if (fs::is_regular_file(call.target().path, size_error)) {
        const auto size = fs::file_size(call.target().path, size_error);
#if !(defined(NIFT_READ_LIMIT_MUTANT) && (NIFT_READ_LIMIT_MUTANT == 1 || NIFT_READ_LIMIT_MUTANT == 5))
        // B01: the read limit before the heap budget (legacy names the limit; NIFT_READ_LIMIT=1g used
        // to report "file exceeds the memory budget" for a file one byte over a 1 GiB limit)
        const auto setting = nift::readlimit::current();
        if (!size_error && setting.valid && size > setting.bytes)
            return fail_host(call, host::HostStatus::Limit,
                             host_error("limit.exceeded",
                                        nift::readlimit::exceeded_message(std::string(name),
                                                                          call.target().path.generic_string(),
                                                                          setting.bytes)),
                             error);
#endif
        if (!size_error && !reserve_result(context, static_cast<std::size_t>(size)))
            return fail_host(call, host::HostStatus::Limit,
                             host_error("limit.exceeded",
                                        std::string(name) + ": file exceeds the memory budget"),
                             error);
    }
#endif
    const ReadOutcome outcome = read_whole(context, call.target().path, data, name, error);
    if (json_source && (outcome == ReadOutcome::ReadFailed || outcome == ReadOutcome::OpenFailed))
        return fail_host(call, host::HostStatus::Fatal,
                         host_error("runtime.invalid_operation", "inject: source is not readable"), error);
    if (outcome != ReadOutcome::Ok) return read_failure(call, outcome, name, error, error);
    host::Observation obs;
#if !defined(NIFT_HOST_MUTANT) || NIFT_HOST_MUTANT != 4
    obs.bytes = data;
#endif
    const std::string size = std::to_string(data.size());
    if (mode == ReadMode::Bytes) {
        obs.size = data.size();
        if (finish_host(call, size, obs, error) != Status::Ok) return Status::Error;
        out = make_bytes(std::vector<std::uint8_t>(data.begin(), data.end()));
    } else if (mode == ReadMode::Cat) {
        if (finish_host(call, size, obs, error) != Status::Ok) return Status::Error;
        emit_program_output(context, data);  // D-072 #1: program output, in program order
        out = Value::null();
    } else {
        if (finish_host(call, size, obs, error) != Status::Ok) return Status::Error;
        out = make_string(std::move(data));
    }
    return Status::Ok;
}

} // namespace

namespace {

Status inject_read_source(const Context& context, const Value* args, std::uint32_t argc, std::string& source,
                          std::string& error) {
    Value value;
    const Status read = read_source(context, args, argc, value, error, "inject", ReadMode::JsonText);
    if (read != Status::Ok) return read;
    source = std::string(string_view_of(value));
    return Status::Ok;
}

Value inject_pair(bool json, Value payload) {
    build::Array result(2);
    result.push(Value::boolean(json));
    result.push(std::move(payload));
    return std::move(result).publish();
}

} // namespace

Status host_inject_prepare(const Context& context, const Value* args, std::uint32_t argc, Value& out,
                           std::string& error) {
    std::string spelling;
    if (!string_arg(args, argc, 0, spelling)) return fail(error, "inject: expected string path");
    std::string source;
    const Status read = inject_read_source(context, args, argc, source, error);
    if (read != Status::Ok) return read;
    Value result;
    const Status parsed = json_parse(context, source, result, error);
    if (parsed == Status::Ok && !result.is(Kind::String)) {
        out = inject_pair(true, std::move(result));
        return Status::Ok;
    }
    // A resource failure while materialising strict JSON is the injection's
    // own limit/memory failure; only an ordinary parse error falls through to
    // the expression evaluator.
    if (parsed != Status::Ok && parsed != Status::Error) return parsed;
    const std::string_view text = source;
    if (parsed == Status::Ok && text.find("$[") == std::string_view::npos) {
        const auto first = text.find_first_not_of(" \t\r\n");
        const auto last = text.find_last_not_of(" \t\r\n");
        if (first == std::string_view::npos || last <= first)
            return fail(error, "inject: source is not readable");
        if (!reserve_result(context, size_mul(text.size(), 2))) return Status::Memory;
        out = inject_pair(true, make_string(nift::detail::unescape_parameter_string(
                                  std::string(text.substr(first + 1, last - first - 1)))));
        return Status::Ok;
    }
    // Non-JSON source, or a top-level JSON string with interpolation: the
    // caller snapshot is built only after this branch is chosen.
    out = inject_pair(false, make_string(std::move(source)));
    return Status::Ok;
}

Status host_inject_eval(const Context& context, const Value* args, std::uint32_t argc, Value& out,
                        std::string& error) {
    if (argc != 2 || !args[0].is(Kind::String) || !args[1].is(Kind::Object))
        return fail(error, "inject: cannot evaluate injected expression");
    return eval_inject_source(context, string_view_of(args[0]), &args[1], out, error);
}

Status host_inject(const Context& context, const Value* args, std::uint32_t argc, Value& out,
                   std::string& error) {
    Value prepared;
    const Status status = host_inject_prepare(context, args, argc, prepared, error);
    if (status != Status::Ok) return status;
    const auto pair = array_items(prepared);
    if (pair.size() != 2) return fail(error, "inject: cannot prepare source");
    if (pair[0].is(Kind::Bool) && pair[0].as_bool()) {
        out = pair[1];
        return Status::Ok;
    }
    Value eval_args[2];
    eval_args[0] = pair[1];
    eval_args[1] = argc >= 2 && args[1].is(Kind::Object) ? args[1] : make_object();
    return host_inject_eval(context, eval_args, 2, out, error);
}

Status host_open(const Context& context, const Value* args, std::uint32_t argc, Value& out, std::string& error) {
    return read_source(context, args, argc, out, error, "open", ReadMode::Text);
}

Status host_open_bytes(const Context& context, const Value* args, std::uint32_t argc, Value& out, std::string& error) {
    return read_source(context, args, argc, out, error, "open_bytes", ReadMode::Bytes);
}

Status host_cat(const Context& context, const Value* args, std::uint32_t argc, Value& out, std::string& error) {
    return read_source(context, args, argc, out, error, "cat", ReadMode::Cat);
}

Status host_sha256_file(const Context& context, const Value* args, std::uint32_t argc, Value& out, std::string& error) {
    HostCall call(context.host, host::HostOp::ReadBytes, "sha256_file");
    if (resolve_arg(context, call, args, argc, 0, "sha256_file", error) != Status::Ok) return Status::Error;
    if (call.begin() != host::HostStatus::Ok) return fail_host(call, call.status(), call.error(), error);
    if (std_stream_target(call.target().path)) context.publish_output();  // a read of our own output (D-073 #3)
    const auto result = nift::crypto::sha256_file(call.target().path);
    switch (result.status) {
        case nift::crypto::Sha256FileStatus::Ok: break;
        case nift::crypto::Sha256FileStatus::NotFound:
        case nift::crypto::Sha256FileStatus::OpenFailed:
            return fail_host(call, host::HostStatus::Recoverable,
                             host_error("io.open_failed", "sha256_file: cannot open path"), error);
        case nift::crypto::Sha256FileStatus::IsDirectory:
            return fail_host(call, host::HostStatus::Fatal,
                             host_error("runtime.invalid_operation", "sha256_file: path is a directory"), error);
        case nift::crypto::Sha256FileStatus::ReadFailed:
            return fail_host(call, host::HostStatus::Recoverable,
                             host_error("io.read_failed", "sha256_file: input failure"), error);
    }
    host::Observation obs;
    obs.size = result.size;
    if (finish_host(call, std::to_string(result.size), obs, error) != Status::Ok) return Status::Error;
    out = make_string(nift::crypto::sha256_hex(result.digest));
    return Status::Ok;
}

Status host_exists(const Context& context, const Value* args, std::uint32_t argc, Value& out, std::string& error) {
    return metadata_op(context, args, argc, out, error, "exists", 0, false);
}

Status host_is_file(const Context& context, const Value* args, std::uint32_t argc, Value& out, std::string& error) {
    return metadata_op(context, args, argc, out, error, "is_file", 1, false);
}

Status host_is_dir(const Context& context, const Value* args, std::uint32_t argc, Value& out, std::string& error) {
    return metadata_op(context, args, argc, out, error, "is_dir", 2, false);
}

Status host_stat(const Context& context, const Value* args, std::uint32_t argc, Value& out, std::string& error) {
    return metadata_op(context, args, argc, out, error, "stat", 0, true);
}


} // namespace nift::rt::natives
