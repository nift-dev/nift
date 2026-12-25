#include "rt/natives/host_file_ops.h"
// rt-lint: cold-file file copy/move/remove operations and the free close(handle)

#include "rt/natives/host_file_handles.h"
#include "rt/natives/host_file_handles_internal.h"
#include "rt/natives/host_stream_handles.h"
#include "rt/shared_state.h"

#include <cstdio>

namespace nift::rt::natives {
using namespace host_handle_detail;

Status handle_close(const Context& context, const Value* args, std::uint32_t argc, Value& out, std::string& error) {
    if (argc != 1 || !args[0].is(Kind::Handle)) {
        error = "close: expected a file or stream handle";
        return Status::Error;
    }
    if (args[0].handle_kind() == HandleKind::File) {  // owner 2026-11-10: legacy's close() takes a stream
        error = "close: expected stream";
        return Status::Error;
    }
    if (args[0].handle_kind() == HandleKind::Stream) return stream_close(context, args, argc, out, error);
    if (args[0].handle_kind() == HandleKind::Channel) {
        SharedOpError failure;
        if (!shared_channel_close(args[0], failure)) {
            error = failure.message;
            if (context.host.error_code) *context.host.error_code = failure.code;
            return Status::Recoverable;
        }
        out = Value();
        return Status::Ok;
    }
    error = "close: expected a file, stream or channel handle";
    return Status::Error;
}

Status file_read_bytes(const Context& context, const Value* args, std::uint32_t argc, Value& out,
                       std::string& error) {
    std::shared_ptr<FileResource> file;
    Status status = Status::Ok;
    if (!resource_arg(context, args, argc, "read_bytes", file, error, status)) return status;
    if (!file->open) { error = "read_bytes: file is not open"; return Status::Error; }
    if (file->mode != "r" && file->mode != "rw") {
        error = "read_bytes: file is not open for reading";
        return Status::Error;
    }
    std::size_t requested = 0;
    if (argc != 2) { error = "read_bytes: expected one byte count"; return Status::Error; }
    if (!number_to_size(args[1], requested)) { error = "read_bytes: invalid byte count"; return Status::Error; }
    const std::size_t base = std::min(file->cursor, file->working.size());
    const std::size_t count = std::min(file->working.size() - base, requested);
    const auto begin = file->working.begin() + static_cast<std::ptrdiff_t>(base);
    out = make_bytes(std::vector<std::uint8_t>(begin, begin + static_cast<std::ptrdiff_t>(count)));
    file->cursor = base + count;
    return Status::Ok;
}

Status file_read_all_bytes(const Context& context, const Value* args, std::uint32_t argc, Value& out,
                           std::string& error) {
    std::shared_ptr<FileResource> file;
    Status status = Status::Ok;
    if (!resource_arg(context, args, argc, "read_all_bytes", file, error, status)) return status;
    if (!file->open) { error = "read_all_bytes: file is not open"; return Status::Error; }
    if (file->mode != "r" && file->mode != "rw") {
        error = "read_all_bytes: file is not open for reading";
        return Status::Error;
    }
    if (!no_args(argc, "read_all_bytes", error)) return Status::Error;
    const std::size_t base = std::min(file->cursor, file->working.size());
    const auto begin = file->working.begin() + static_cast<std::ptrdiff_t>(base);
    out = make_bytes(std::vector<std::uint8_t>(begin, file->working.end()));
    file->cursor = file->working.size();
    return Status::Ok;
}

Status file_cat(const Context& context, const Value* args, std::uint32_t argc, Value& out, std::string& error) {
    std::shared_ptr<FileResource> file;
    Status status = Status::Ok;
    if (!resource_arg(context, args, argc, "cat", file, error, status)) return status;
    if (!file->open) { error = "cat: file is not open"; return Status::Error; }
    if (file->mode != "r" && file->mode != "rw") {
        error = "cat: file is not open for reading";
        return Status::Error;
    }
    if (!no_args(argc, "cat", error)) return Status::Error;
    emit_program_output(context, file->working);
    out = Value::null();
    return Status::Ok;
}

Status file_save(const Context& context, const Value* args, std::uint32_t argc, Value& out, std::string& error) {
    std::shared_ptr<FileResource> file;
    Status status = Status::Ok;
    if (!resource_arg(context, args, argc, "save", file, error, status)) return status;
    if (!file->open) { error = "save: file is not open"; return Status::Error; }
    if (file->mode == "r") { error = "save: file is not open for writing"; return Status::Error; }
    if (!no_args(argc, "save", error)) return Status::Error;
    HostCall call(context.host, host::HostOp::Save, "save");
    call.adopt(file->path);
    if (call.begin() != host::HostStatus::Ok) { error = call.error().message; return Status::Error; }
#if defined(NIFT_SAVE_MUTANT) && NIFT_SAVE_MUTANT == 6  // test-only: a temporary file before the classification
    if (std::FILE* early = std::fopen((file->path.string() + ".nift-tmp-early").c_str(), "wbx")) std::fclose(early);
#endif
    SaveTarget checked;  // D-074, D-091 #5: refused before the dirty check and before any temporary file
    if (!save_target(file->path, checked, error)) {
        if (context.host.error_code) *context.host.error_code = "io.write_failed";
        call.fail(host::HostStatus::Recoverable, host_error("io.write_failed", error));
        return Status::Recoverable;
    }
    if (!file->dirty) { call.succeed(); out = Value::null(); return Status::Ok; }
    if (file->std_stream) context.publish_output();  // D-073 #3 (save()'s replacement of the target is F-save's)
    const fs::path& target = checked.resolved;
    std::error_code ec;
    const auto parent = target.parent_path();
    if (!parent.empty() && !fs::exists(parent, ec)) {
        error = "save: parent directory does not exist";
        if (context.host.error_code) *context.host.error_code = "io.write_failed";
        call.fail(host::HostStatus::Recoverable, host_error("io.write_failed", error));
        return Status::Recoverable;
    }
    const fs::perms perms = fs::exists(target, ec) && !ec ? fs::status(target, ec).permissions() : fs::perms::unknown;
    fs::path temp = target;
    temp += save_temp_suffix();
    {
        std::FILE* output = open_save_temp(temp);  // exclusive: never through an existing name or symlink
        if (!output) {
            error = "save: cannot create temporary file";
            if (context.host.error_code) *context.host.error_code = "io.write_failed";
            call.fail(host::HostStatus::Recoverable, host_error("io.write_failed", error));
            return Status::Recoverable;
        }
        const bool written = std::fwrite(file->working.data(), 1, file->working.size(), output) == file->working.size();
        if (std::fclose(output) != 0 || !written) {
            fs::remove(temp, ec);
            error = "save: temporary write failed";
            if (context.host.error_code) *context.host.error_code = "io.write_failed";
            call.fail(host::HostStatus::Recoverable, host_error("io.write_failed", error));
            return Status::Recoverable;
        }
    }
    if (perms != fs::perms::unknown) fs::permissions(temp, perms, ec);
    if (!save_target_unchanged(checked, error)) {  // D-093: revalidated just before the rename
        fs::remove(temp, ec);
        if (context.host.error_code) *context.host.error_code = "io.write_failed";
        call.fail(host::HostStatus::Recoverable, host_error("io.write_failed", error));
        return Status::Recoverable;
    }
#if defined(NIFT_SAVE_MUTANT) && NIFT_SAVE_MUTANT == 7  // test-only: the target written in place, not replaced
    const bool replaced = static_cast<bool>(std::ofstream(target, std::ios::binary) << file->working) &&
                          fs::remove(temp, ec);
#else
    const bool replaced = filesystem::replace_file_atomic(temp, target);
#endif
    if (!replaced) {
        error = "save: atomic replace failed";
        if (context.host.error_code) *context.host.error_code = "io.atomic_replace_failed";
        call.fail(host::HostStatus::Recoverable, host_error("io.atomic_replace_failed", error));
        return Status::Recoverable;
    }
    file->saved_is_working = true;
    file->saved.clear();
    file->dirty = false;
    file->existed_at_open = true;
    call.succeed();
    out = Value::null();
    return Status::Ok;
}

Status file_copy(const Context& context, const Value* args, std::uint32_t argc, Value& out, std::string& error) {
    std::shared_ptr<FileResource> file;
    Status status = Status::Ok;
    if (!resource_arg(context, args, argc, "copy", file, error, status)) return status;
    if (file->open) { error = "copy: file must be closed"; return Status::Error; }
    if (argc != 2) { error = "copy: invalid arguments"; return Status::Error; }
    fs::path dest;
    if (!resolve_path(context, "copy", args[1], dest, error, status)) return status;
    std::error_code ec;
    if (fs::is_directory(dest, ec)) dest = (dest / file->path.filename()).lexically_normal();
    host_fs_detail::observe_copy_source(context, file->path);
    HostCall call(context.host, host::HostOp::CopyTo, "copy");
    call.adopt(dest);
    if (call.begin() != host::HostStatus::Ok) { error = call.error().message; return Status::Error; }
    fs::copy_file(file->path, dest, fs::copy_options::overwrite_existing, ec);
    if (ec) {
        call.fail(host::HostStatus::Recoverable, host_error("io.copy_failed", "copy: " + ec.message()));
        error = "copy: " + ec.message();
        if (context.host.error_code) *context.host.error_code = "io.copy_failed";
        return Status::Recoverable;
    }
    call.succeed();
    auto copy = std::make_shared<FileResource>();
    copy->path = dest;
    return create_handle(context, "copy", HandleKind::File, copy, out, error);
}

Status file_move(const Context& context, const Value* args, std::uint32_t argc, Value& out, std::string& error) {
    std::shared_ptr<FileResource> file;
    Status status = Status::Ok;
    if (!resource_arg(context, args, argc, "move", file, error, status)) return status;
    if (file->open) { error = "move: file must be closed"; return Status::Error; }
    if (argc != 2) { error = "move: invalid arguments"; return Status::Error; }
    fs::path dest;
    if (!resolve_path(context, "move", args[1], dest, error, status)) return status;
    std::error_code ec;
    if (fs::is_directory(dest, ec)) dest = (dest / file->path.filename()).lexically_normal();
    HostCall to(context.host, host::HostOp::MoveTo, "move");
    HostCall from(context.host, host::HostOp::MoveFrom, "move");
    to.adopt(dest);
    from.adopt(file->path);
    const host::HostStatus to_status = to.begin();
    const host::HostStatus from_status = from.begin();
    if (to_status != host::HostStatus::Ok || from_status != host::HostStatus::Ok) {
        // Both HostCalls were begun: complete the one that refused and fail
        // the other with the same outcome, so neither is left unfinished
        // (which would emit a spurious internal.host_call at destruction).
        const host::HostStatus status = to_status != host::HostStatus::Ok ? to_status : from_status;
        const host::HostError failure = to_status != host::HostStatus::Ok ? to.error() : from.error();
        to.fail(status, failure);
        from.fail(status, failure);
        error = failure.message;
        return Status::Error;
    }
    bool partial = false;
    filesystem::move_path(file->path, dest, ec, &partial);
    if (ec) {
        host_fs_detail::observe_copy_source(context, file->path);
        const std::string message = partial
            ? "move: copied to " + dest.generic_string() + " but could not remove the source " +
                  file->path.generic_string() + ": " + ec.message()
            : "move: " + ec.message();
        to.fail(host::HostStatus::Recoverable, host_error("io.move_failed", message));
        from.fail(host::HostStatus::Recoverable, host_error("io.move_failed", message));
        error = message;
        if (context.host.error_code) *context.host.error_code = "io.move_failed";
        return Status::Recoverable;
    }
    to.succeed();
    from.succeed();
    host_fs_detail::observe_move_absence(context, file->path);
    file->path = dest;
    auto moved = std::make_shared<FileResource>();
    moved->path = dest;
    return create_handle(context, "move", HandleKind::File, moved, out, error);
}

Status file_remove(const Context& context, const Value* args, std::uint32_t argc, Value& out, std::string& error) {
    std::shared_ptr<FileResource> file;
    Status status = Status::Ok;
    if (!resource_arg(context, args, argc, "remove", file, error, status)) return status;
    if (file->open) { error = "remove: file must be closed"; return Status::Error; }
    if (!no_args(argc, "remove", error)) return Status::Error;
    std::error_code ec;
    if (fs::is_directory(file->path, ec)) {
        error = "remove: directories are not removed recursively";
        return Status::Error;
    }
    HostCall call(context.host, host::HostOp::Remove, "remove");
    call.adopt(file->path);
    if (call.begin() != host::HostStatus::Ok) { error = call.error().message; return Status::Error; }
    if (!fs::remove(file->path, ec) && ec) {
        call.fail(host::HostStatus::Recoverable, host_error("io.remove_failed", "remove: " + ec.message()));
        error = "remove: " + ec.message();
        if (context.host.error_code) *context.host.error_code = "io.remove_failed";
        return Status::Recoverable;
    }
    call.succeed();
    out = Value::null();
    return Status::Ok;
}

Status file_eof(const Context& context, const Value* args, std::uint32_t argc, Value& out, std::string& error) {
    std::shared_ptr<FileResource> file;
    Status status = Status::Ok;
    if (!resource_arg(context, args, argc, "eof", file, error, status)) return status;
    if (!file->open) { error = "eof: file is not open"; return Status::Error; }
    if (file->mode != "r" && file->mode != "rw") { error = "eof: file is not open for reading"; return Status::Error; }
    if (!no_args(argc, "eof", error)) return Status::Error;
    out = Value::boolean(file->cursor >= file->working.size());
    return Status::Ok;
}

} // namespace nift::rt::natives
