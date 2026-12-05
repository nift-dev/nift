// CP16 VM host built-ins: writes and executable lookup.
// rt-lint: cold-file host I/O
#include "rt/natives/host_fs_write.h"

#include "rt/natives/host_fs_internal.h"
#include "rt/natives/host_fs_observe.h"

namespace nift::rt::natives {
using namespace host_fs_detail;

Status host_touch(const Context& context, const Value* args, std::uint32_t argc, Value& out, std::string& error) {
    HostCall call(context.host, host::HostOp::Touch, "touch");
    if (resolve_arg(context, call, args, argc, 0, "touch", error) != Status::Ok) return Status::Error;
    if (call.begin() != host::HostStatus::Ok) return fail_host(call, call.status(), call.error(), error);
    std::ofstream file(call.target().path, std::ios::app);
    if (!file)
        return fail_host(call, host::HostStatus::Recoverable,
                         host_error("io.create_failed", "touch: cannot open path"), error);
    if (finish_host(call, std::string(), host::Observation{}, error) != Status::Ok) return Status::Error;
    out = Value::null();
    return Status::Ok;
}

Status host_mkdir(const Context& context, const Value* args, std::uint32_t argc, Value& out, std::string& error) {
    HostCall call(context.host, host::HostOp::Mkdir, "make_dir");
    if (resolve_arg(context, call, args, argc, 0, "make_dir", error) != Status::Ok) return Status::Error;
    if (call.begin() != host::HostStatus::Ok) return fail_host(call, call.status(), call.error(), error);
    std::error_code ec;
    fs::create_directories(call.target().path, ec);
    if (ec)
        return fail_host(call, host::HostStatus::Recoverable,
                         host_error("io.create_failed", "make_dir: " + ec.message()), error);
    if (finish_host(call, std::string(), host::Observation{}, error) != Status::Ok) return Status::Error;
    out = Value::null();
    return Status::Ok;
}

namespace {

Status remove_resolved(const Context& context, const std::vector<fs::path>& paths, Value& out,
                       std::string& error) {
    for (const fs::path& path : paths) {
        HostCall call(context.host, host::HostOp::Remove, "remove");
        call.adopt(path);
        std::error_code ec;
        if (fs::is_directory(path, ec)) {
            const host::HostError directory_error =
                host_error("runtime.invalid_operation", "remove: directories are not removed recursively");
            return fail_host(call, host::HostStatus::Fatal, directory_error, error);
        }
        if (call.begin() != host::HostStatus::Ok) return fail_host(call, call.status(), call.error(), error);
        fs::remove(path, ec);
        if (ec)
            return fail_host(call, host::HostStatus::Recoverable,
                             host_error("io.remove_failed", "remove: " + ec.message()), error);
        if (finish_host(call, std::string(), host::Observation{}, error) != Status::Ok) return Status::Error;
    }
    out = Value::null();
    return Status::Ok;
}

Status copy_resolved(const Context& context, const std::vector<fs::path>& sources, const fs::path& destination,
                     Value& out, std::string& error) {
    std::error_code ec;
    const bool destination_directory = fs::is_directory(destination, ec);
    if (sources.size() > 1 && !destination_directory)
        return fail(error, "copy: destination must be an existing directory for multiple sources");
    for (const fs::path& source : sources) {
        const fs::path target = destination_directory ? destination / source.filename() : destination;
        observe_copy_source(context, source);  // N2: cp records its source as read
        HostCall call(context.host, host::HostOp::CopyTo, "copy");
        call.adopt(target);
        if (call.begin() != host::HostStatus::Ok) return fail_host(call, call.status(), call.error(), error);
        std::error_code copy_error;
        fs::copy_file(source, target, fs::copy_options::overwrite_existing, copy_error);
        if (copy_error)
            return fail_host(call, host::HostStatus::Recoverable,
                             host_error("io.copy_failed", "copy: " + copy_error.message()), error);
        if (finish_host(call, std::string(), host::Observation{}, error) != Status::Ok) return Status::Error;
    }
    out = Value::null();
    return Status::Ok;
}

Status move_resolved(const Context& context, const std::vector<fs::path>& sources, const fs::path& destination,
                     Value& out, std::string& error) {
    std::error_code directory_error;
    const bool destination_directory = fs::is_directory(destination, directory_error);
    if (sources.size() > 1 && !destination_directory)
        return fail(error, "move: destination must be an existing directory for multiple sources");
    for (const fs::path& source : sources) {
        const fs::path target = destination_directory ? destination / source.filename() : destination;
        HostCall to(context.host, host::HostOp::MoveTo, "move");
        HostCall from(context.host, host::HostOp::MoveFrom, "move");
        to.adopt(target);
        from.adopt(source);
        const host::HostStatus to_status = to.begin();
        const host::HostStatus from_status = from.begin();
        if (to_status != host::HostStatus::Ok || from_status != host::HostStatus::Ok) {
            // Both calls are begun; finish both before returning so a refused
            // move leaves no unfinished HostCall (spurious internal.host_call).
            const host::HostStatus status = to_status != host::HostStatus::Ok ? to_status : from_status;
            const host::HostError host_error_value = to_status != host::HostStatus::Ok ? to.error() : from.error();
            to.fail(status, host_error_value);
            from.fail(status, host_error_value);
            return fail_host(to_status != host::HostStatus::Ok ? to : from, status, host_error_value, error);
        }
        std::error_code move_error;
        bool partial = false;
        ::filesystem::move_path(source, target, move_error, &partial);
        if (move_error) {
            observe_copy_source(context, source);  // N2: a failed move still reads the source
            const std::string message = partial
                ? "move: copied to " + target.generic_string() + " but could not remove the source " +
                      source.generic_string() + ": " + move_error.message()
                : "move: " + move_error.message();
            const host::HostStatus status = host::HostStatus::Recoverable;
            const host::HostError host_error_value = host_error("io.move_failed", message);
            to.fail(status, host_error_value);
            from.fail(status, host_error_value);
            error = message;
            return host_status(status);
        }
        if (finish_host(to, std::string(), host::Observation{}, error) != Status::Ok) return Status::Error;
        if (finish_host(from, std::string(), host::Observation{}, error) != Status::Ok) return Status::Error;
        observe_move_absence(context, source);  // N2: successful mv records source absence
    }
    out = Value::null();
    return Status::Ok;
}

Status collect_destination(const Context& context, const Value& value, std::string_view operation,
                           std::vector<fs::path>& destinations, std::string& error) {
    bool globbed = false;
    const Status status = collect_paths(context, value, operation, destinations, globbed, error);
    // Legacy reports an invalid destination as a single diagnostic. Keep
    // resource limits distinct from an invalid path or destination value.
    if (status == Status::Error || (status == Status::Ok && destinations.size() != 1))
        return fail(error, std::string(operation) + ": destination must be one path");
    return status;
}

std::string_view staged_name(std::uint32_t operation) {
    switch (operation & 3u) {
        case 1: return "copy";
        case 2: return "move";
        default: return "remove";
    }
}

bool staged_source_list(std::uint32_t operation) { return (operation & 3u) == 1u || (operation & 3u) == 2u; }

Status array_paths(const Value& value, std::vector<fs::path>& out) {
    for (const Value& item : array_items(value)) {
        if (!item.is(Kind::String)) return Status::Internal;
        out.emplace_back(string_view_of(item));
    }
    return Status::Ok;
}

} // namespace

Status host_remove(const Context& context, const Value* args, std::uint32_t argc, Value& out, std::string& error) {
    if (argc == 0) return fail(error, "remove: expected at least one path");
    std::vector<fs::path> paths;
    bool globbed = false;
    for (std::uint32_t i = 0; i < argc; ++i)
        if (collect_paths(context, args[i], "remove", paths, globbed, error) != Status::Ok) return Status::Error;
    (void)globbed;
    return remove_resolved(context, paths, out, error);
}

Status host_cp(const Context& context, const Value* args, std::uint32_t argc, Value& out, std::string& error) {
    if (argc < 2) return fail(error, "copy: expected source(s) and destination");
    std::vector<fs::path> sources;
    bool globbed = false;
    for (std::uint32_t i = 0; i + 1 < argc; ++i)
        if (collect_paths(context, args[i], "copy", sources, globbed, error) != Status::Ok) return Status::Error;
    if (sources.empty()) return fail(error, "copy: glob matched no source files");
    std::vector<fs::path> destinations;
    const Status destination_status = collect_destination(context, args[argc - 1], "copy", destinations, error);
    if (destination_status != Status::Ok) return destination_status;
    return copy_resolved(context, sources, destinations.front(), out, error);
}

Status host_copy(const Context& context, const Value* args, std::uint32_t argc, Value& out, std::string& error) {
    return host_cp(context, args, argc, out, error);
}

Status host_mv(const Context& context, const Value* args, std::uint32_t argc, Value& out, std::string& error) {
    if (argc < 2) return fail(error, "move: expected source(s) and destination");
    std::vector<fs::path> sources;
    bool globbed = false;
    for (std::uint32_t i = 0; i + 1 < argc; ++i)
        if (collect_paths(context, args[i], "move", sources, globbed, error) != Status::Ok) return Status::Error;
    if (sources.empty()) return fail(error, "move: glob matched no source files");
    std::vector<fs::path> destinations;
    const Status destination_status = collect_destination(context, args[argc - 1], "move", destinations, error);
    if (destination_status != Status::Ok) return destination_status;
    return move_resolved(context, sources, destinations.front(), out, error);
}

Status path_stage_add(const Context& context, const Value* args, std::uint32_t argc, Value& out,
                      std::string& error) {
    if (argc != 3 || !args[0].is(Kind::Array) || !args[2].is(Kind::Int))
        return fail(error, "path stage: bad arguments");
    const std::uint32_t operation = static_cast<std::uint32_t>(args[2].as_int());
    const std::string_view name = staged_name(operation);
    std::vector<fs::path> added;
    bool globbed = false;
    Status status = collect_paths(context, args[1], name, added, globbed, error);
    (void)globbed;
    if ((operation & 8u) != 0) {  // destination operand
        if (status == Status::Error)
            return fail(error, std::string(name) + ": destination must be one path");
        if (status != Status::Ok) return status;
        if (array_size(args[0]) + added.size() != 1)
            return fail(error, std::string(name) + ": destination must be one path");
    } else if (status != Status::Ok) {
        return status;
    }
    if ((operation & 4u) != 0 && staged_source_list(operation) && array_size(args[0]) + added.size() == 0)
        return fail(error, std::string(name) + ": glob matched no source files");
    ArrayBuilder result(array_size(args[0]) + added.size());
    for (const Value& item : array_items(args[0]))
        if (!result.push(context, item)) return Status::Memory;
    for (const fs::path& path : added)
        if (!result.push(context, make_string(path.generic_string()))) return Status::Memory;
    out = result.finish();
    return Status::Ok;
}

Status path_stage_commit(const Context& context, const Value* args, std::uint32_t argc, Value& out,
                         std::string& error) {
    if (argc != 3 || !args[0].is(Kind::Array) || !args[2].is(Kind::Int))
        return fail(error, "path stage: bad arguments");
    const std::uint32_t operation = static_cast<std::uint32_t>(args[2].as_int());
    const std::string_view name = staged_name(operation);
    std::vector<fs::path> sources;
    if (array_paths(args[0], sources) != Status::Ok) return Status::Internal;
    if (!staged_source_list(operation)) return remove_resolved(context, sources, out, error);
    if (!args[1].is(Kind::Array) || array_size(args[1]) != 1)
        return fail(error, std::string(name) + ": destination must be one path");
    std::vector<fs::path> destinations;
    if (array_paths(args[1], destinations) != Status::Ok) return Status::Internal;
    if (sources.empty()) return fail(error, std::string(name) + ": glob matched no source files");
    return operation & 3u ? (operation & 3u) == 1u
                                ? copy_resolved(context, sources, destinations.front(), out, error)
                                : move_resolved(context, sources, destinations.front(), out, error)
                          : remove_resolved(context, sources, out, error);
}

Status host_which(const Context&, const Value* args, std::uint32_t argc, Value& out, std::string& error) {
    std::string name;
    (void)argc;
    if (!string_arg(args, argc, 0, name)) return fail(error, "which: expected command name");
    static const std::unordered_set<std::string> builtins = {
        "ls", "cd", "pwd", "cat", "touch", "exists", "cp", "mv", "rm", "mkdir", "copy", "move",
        "remove", "make_dir", "run", "cmd",
    };
    if (builtins.count(name)) {
        out = make_string("nift:" + name);
        return Status::Ok;
    }
    std::string path;
    if (nift_find_executable(name, path)) out = make_string(path);
    else out = Value::null();
    return Status::Ok;
}


} // namespace nift::rt::natives
