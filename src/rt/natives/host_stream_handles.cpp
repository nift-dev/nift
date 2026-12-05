#include "rt/natives/host_stream_handles.h"
// rt-lint: cold-file stream methods, per-call host I/O

#include "rt/natives/host_file_handles_internal.h"
#include "ReadLimit.h"
#include "rt/natives/support.h"
#include "rt/string.h"
namespace nift::rt::natives {
using namespace host_handle_detail;

namespace {

Status stream_read_failure(const Context& context, std::string_view operation, std::string& error) {
    error = std::string(operation) + ": input failure";
    if (context.host.error_code) *context.host.error_code = "stream.read_failed";
    return Status::Recoverable;
}

Status stream_limit(const Context& context, std::string message, const char* code, std::string& error) {
    error = std::move(message);
    if (context.host.error_code) *context.host.error_code = code;
    return Status::Limit;
}

Status stream_invalid_setting(const Context& context, const nift::readlimit::Setting& setting,
                              std::string_view operation, std::string& error) {
    error = nift::readlimit::invalid_message(std::string(operation), setting);
    if (context.host.error_code) *context.host.error_code = "runtime.invalid_argument";
    return Status::Error;
}

Value stream_read_value(std::string text) { return make_string(std::move(text)); }
Value stream_read_value(std::vector<std::uint8_t> bytes) { return make_bytes(std::move(bytes)); }

template <typename Buffer>
Status stream_read_impl(const Context& context, StreamResource& stream, std::size_t requested, bool all,
                        std::string_view operation, Value& out, std::string& error) {
    const nift::readlimit::Setting setting = nift::readlimit::current();
    if (!setting.valid) return stream_invalid_setting(context, setting, operation, error);
    const std::uint64_t limit = setting.bytes;
#if defined(NIFT_READ_LIMIT_MUTANT) && NIFT_READ_LIMIT_MUTANT == 8
    // mutant 8: the pre-C53 check, on the requested count instead of the bytes read
    if (!all && static_cast<std::uint64_t>(requested) > limit)
        return stream_limit(context,
                            nift::readlimit::exceeded_message(std::string(operation),
                                                              "a read of " + stream.path.generic_string(), limit),
                            "limit.exceeded", error);
#endif
    // C53 (review of B01, F1; combined-b3-b5.md section 45): the limit applies to the bytes read,
    // as legacy's read_bounded does, not to the count asked for: read(n) with n > limit on a stream
    // of at most `limit` bytes returns them. At most min(n, limit) bytes are read and buffered; when
    // more were asked for, one byte more is probed to prove "too large".
    const std::uint64_t max_bytes =
        all ? limit : std::min<std::uint64_t>(static_cast<std::uint64_t>(requested), limit);
    const bool probe = all || static_cast<std::uint64_t>(requested) > limit;

    Buffer data(context);
    char buffer[64 * 1024];
    std::uint64_t total = 0;
    while (total < max_bytes) {
        const std::uint64_t room = max_bytes - total;
        const std::size_t ask = static_cast<std::size_t>(std::min<std::uint64_t>(room, sizeof buffer));
        stream.input->read(buffer, static_cast<std::streamsize>(ask));
        const std::streamsize got_signed = stream.input->gcount();
        if (stream.input->bad()) return stream_read_failure(context, operation, error);
        if (got_signed <= 0) break;
        const std::uint64_t got = static_cast<std::uint64_t>(got_signed);
        if (total + got > limit)
            return stream_limit(context,
                                nift::readlimit::exceeded_message(std::string(operation),
                                                                  (all ? "the rest of " : "a read of ") +
                                                                      stream.path.generic_string(),
                                                                  limit),
                                "limit.exceeded", error);
#if !(defined(NIFT_READ_LIMIT_MUTANT) && NIFT_READ_LIMIT_MUTANT == 2)
        // B01: grow within the bound of this read (the limit, or a smaller count; ReadLimit.h
        // growth_target), as read_line does: BudgetedText's own doubling would hold 2 x a limit that
        // is not a power of two while it grows.
        if (got > data.capacity() - data.size() && data.size() + got > kUncheckedBytes / 2 &&
            !data.reserve(static_cast<std::size_t>(nift::readlimit::growth_target(
                data.capacity(), data.size() + got, max_bytes, nift::readlimit::kChunk))))
            return stream_limit(context, std::string(operation) + ": file exceeds the memory budget",
                                "limit.exceeded", error);
#endif
        if (!data.append(std::string_view(buffer, static_cast<std::size_t>(got))))
            return stream_limit(context, std::string(operation) + ": file exceeds the memory budget",
                                "limit.exceeded", error);
        total += got;
        if (static_cast<std::size_t>(got) < ask) break;
    }
    if (probe && total == limit && stream.input->good()) {
        char extra = 0;
        stream.input->read(&extra, 1);
        if (stream.input->bad()) return stream_read_failure(context, operation, error);
        if (stream.input->gcount() > 0)
            return stream_limit(context,
                                nift::readlimit::exceeded_message(std::string(operation),
                                                                  (all ? "the rest of " : "a read of ") +
                                                                      stream.path.generic_string(),
                                                                  limit),
                                "limit.exceeded", error);
    }
    auto result = data.take();
    // Publish the same allocation. Charge its retained capacity, including
    // any unused bytes, before transferring ownership to the VM heap.
    const std::size_t retained = result.capacity();
    if (!reserve_result(context, retained))
        return stream_limit(context, std::string(operation) + ": file exceeds the memory budget",
                            "limit.exceeded", error);
    out = stream_read_value(std::move(result));
    return Status::Ok;
}

Status read_byte_stream(const Context& context, const Value* args, std::uint32_t argc, bool all,
                        Value& out, std::string& error) {
    const std::string operation = all ? "read_all_bytes" : "read_bytes";
    std::shared_ptr<StreamResource> stream;
    Status status = Status::Ok;
    if (!stream_arg(context, args, argc, operation, stream, error, status)) return status;
    if (stream->kind != StreamResource::Kind::Input || !stream->open || !stream->input) {
        error = operation + ": expected input stream";
        return Status::Error;
    }
    if (stream->input->bad()) return stream_read_failure(context, operation, error);
    std::size_t count = 0;
    if (all) {
        if (!no_args(argc, "read_all_bytes", error)) return Status::Error;
    } else if (argc != 2 || !number_to_size(args[1], count)) {
        error = argc == 2 ? "read_bytes: invalid byte count" : "read_bytes: expected byte count on input stream";
        return Status::Error;
    }
    return stream_read_impl<BudgetedBytes>(context, *stream, count, all, operation, out, error);
}

} // namespace

Status stream_read(const Context& context, const Value* args, std::uint32_t argc, Value& out, std::string& error) {
    std::shared_ptr<StreamResource> stream;
    Status status = Status::Ok;
    if (!stream_arg(context, args, argc, "read", stream, error, status)) return status;
    if (stream->kind != StreamResource::Kind::Input || !stream->open || !stream->input) {
        error = "read: stream is not open for reading";
        return Status::Error;
    }
    std::size_t count = std::numeric_limits<std::size_t>::max();
    bool all = true;
    if (argc == 2) {
        std::int64_t requested = 0;
        if (!number_to_i64(args[1], requested) || requested < 0) {
            error = "read: invalid byte count";
            return Status::Error;
        }
        count = static_cast<std::size_t>(requested);
        all = false;
    } else if (argc > 2) { error = "read: expected zero or one byte count"; return Status::Error; }
    return stream_read_impl<BudgetedText>(context, *stream, count, all, "read", out, error);
}

Status stream_read_all(const Context& context, const Value* args, std::uint32_t argc, Value& out,
                       std::string& error) {
    std::shared_ptr<StreamResource> stream;
    Status status = Status::Ok;
    if (!stream_arg(context, args, argc, "read_all", stream, error, status)) return status;
    if (stream->kind != StreamResource::Kind::Input || !stream->open || !stream->input) {
        error = "read_all: stream is not open for reading";
        return Status::Error;
    }
    if (!no_args(argc, "read_all", error)) return Status::Error;
    return stream_read_impl<BudgetedText>(context, *stream, 0, true, "read_all", out, error);
}

Status stream_read_bytes(const Context& context, const Value* args, std::uint32_t argc, Value& out,
                         std::string& error) {
    return read_byte_stream(context, args, argc, false, out, error);
}

Status stream_read_all_bytes(const Context& context, const Value* args, std::uint32_t argc, Value& out,
                             std::string& error) {
    return read_byte_stream(context, args, argc, true, out, error);
}

Status stream_read_line(const Context& context, const Value* args, std::uint32_t argc, Value& out,
                        std::string& error) {
    std::shared_ptr<StreamResource> stream;
    Status status = Status::Ok;
    if (!stream_arg(context, args, argc, "read_line", stream, error, status)) return status;
    if (stream->kind != StreamResource::Kind::Input || !stream->open || !stream->input) {
        error = "read_line: stream is not open for reading";
        return Status::Error;
    }
    if (!no_args(argc, "read_line", error)) return Status::Error;
    const nift::readlimit::Setting setting = nift::readlimit::current();
    if (!setting.valid) return stream_invalid_setting(context, setting, "read_line", error);
    BudgetedText line(context);
    bool extracted = false;
    char c = 0;
    while (stream->input->get(c)) {
        extracted = true;
        if (c == '\n') break;
#if defined(NIFT_READ_LIMIT_MUTANT) && NIFT_READ_LIMIT_MUTANT == 4
        if (false)  // mutant 4: no read_line limit check
#else
        if (line.size() >= setting.bytes)
#endif
            return stream_limit(context,
                                nift::readlimit::exceeded_message("read_line",
                                                                  "a line of " + stream->path.generic_string(),
                                                                  setting.bytes),
                                "limit.exceeded", error);
#if !(defined(NIFT_READ_LIMIT_MUTANT) && NIFT_READ_LIMIT_MUTANT == 2)
        // B01: the line buffer grows within the limit (ReadLimit.h growth_target: doubling, then
        // straight to the limit), never past it: BudgetedText's own doubling took a line bounded at
        // 64 MiB to a 120 MiB buffer, a bad_alloc under an address-space limit (exit 70) on an
        // endless line (/dev/zero) instead of the limit error.
        if (line.size() == line.capacity() && line.size() >= kUncheckedBytes / 2 &&
            !line.reserve(static_cast<std::size_t>(nift::readlimit::growth_target(
                line.capacity(), static_cast<std::uint64_t>(line.size()) + 1, setting.bytes, 0))))
            return stream_limit(context, "read_line: file exceeds the memory budget", "limit.exceeded", error);
#endif
        if (!line.append(std::string_view(&c, 1)))
            return stream_limit(context, "read_line: file exceeds the memory budget", "limit.exceeded", error);
    }
    if (stream->input->bad()) return stream_read_failure(context, "read_line", error);
    if (!extracted) { out = Value::null(); return Status::Ok; }
    std::string text = line.take();
    const std::size_t retained = text.capacity();
    if (!reserve_result(context, retained))
        return stream_limit(context, "read_line: file exceeds the memory budget", "limit.exceeded", error);
    out = make_string(std::move(text));
    return Status::Ok;
}

Status stream_eof(const Context& context, const Value* args, std::uint32_t argc, Value& out, std::string& error) {
    std::shared_ptr<StreamResource> stream;
    Status status = Status::Ok;
    if (!stream_arg(context, args, argc, "eof", stream, error, status)) return status;
    if (stream->kind != StreamResource::Kind::Input || !stream->open || !stream->input) {
        error = "eof: stream is not open for reading";
        return Status::Error;
    }
    if (!no_args(argc, "eof", error)) return Status::Error;
    out = Value::boolean(stream->input->peek() == std::char_traits<char>::eof());
    return Status::Ok;
}

enum class StreamWriteMode { Value, Bytes, Line };

static Status stream_write_argument(const Context& context, const Value* args, std::uint32_t argc,
                                    Value& out, std::string& error, StreamWriteMode mode) {
    std::shared_ptr<StreamResource> stream;
    Status status = Status::Ok;
    const bool bytes_only = mode == StreamWriteMode::Bytes;
    if (!stream_arg(context, args, argc, bytes_only ? "write_bytes" : "write", stream, error, status)) return status;
    const bool bytes_in_line = mode == StreamWriteMode::Line && argc == 2 && args[1].is(Kind::Bytes);
    if (stream->kind != StreamResource::Kind::Output || !stream->open || !stream->output) {
        error = bytes_only ? "write_bytes: expected one bytes value on output stream" :
                bytes_in_line ? "write_line: expected one value on output stream" :
                                "write: stream is not open for writing";
        return Status::Error;
    }
    if (argc != 2) {
        error = bytes_only ? "write_bytes: expected one bytes value on output stream" : "write: expected one value";
        return Status::Error;
    }
    if (bytes_only && !args[1].is(Kind::Bytes)) { error = "write_bytes: expected bytes"; return Status::Error; }
    if (bytes_in_line) { error = "write_line: value is not directly renderable"; return Status::Error; }
    if (!host_fs_detail::guard_write(context, bytes_only ? "write_bytes" : "write", stream->path, false,
                                     error)) return Status::Error;
    std::string scratch;
    std::string_view data;
    if (args[1].is(Kind::Bytes)) {
        const auto& octets = bytes_of(args[1]);
        data = std::string_view(reinterpret_cast<const char*>(octets.data()), octets.size());
    } else if (!render_arg(args[1], scratch, data)) {
        error = "write: value is not directly renderable";
        return Status::Error;
    }
#if !(defined(NIFT_OUTPUT_ORDER_MUTANT) && NIFT_OUTPUT_ORDER_MUTANT == 5)  // test-only: no publish before write
    if (stream->std_stream) context.publish_output();  // D-073 #3: a write may overflow into the descriptor
#endif
    stream->output->write(data.data(), static_cast<std::streamsize>(data.size()));
    if (!*stream->output) {
        error = bytes_only ? "write_bytes: output failure" : "write: output failure";
        if (context.host.error_code) *context.host.error_code = "stream.write_failed";
        return Status::Recoverable;
    }
    out = Value::null();
    return Status::Ok;
}

Status stream_write(const Context& context, const Value* args, std::uint32_t argc, Value& out, std::string& error) {
    return stream_write_argument(context, args, argc, out, error, StreamWriteMode::Value);
}

Status stream_write_bytes(const Context& context, const Value* args, std::uint32_t argc, Value& out,
                         std::string& error) {
    return stream_write_argument(context, args, argc, out, error, StreamWriteMode::Bytes);
}

Status stream_write_line(const Context& context, const Value* args, std::uint32_t argc, Value& out,
                         std::string& error) {
    if (argc != 2) { error = "write_line: expected one value"; return Status::Error; }
    Value newline = make_string("\n");
    Value first[2] = {args[0], args[1]};
    Status status = stream_write_argument(context, first, 2, out, error, StreamWriteMode::Line);
    if (status != Status::Ok) return status;
    Value second[2] = {args[0], newline};
    return stream_write(context, second, 2, out, error);
}

Status stream_flush(const Context& context, const Value* args, std::uint32_t argc, Value& out, std::string& error) {
    std::shared_ptr<StreamResource> stream;
    Status status = Status::Ok;
    if (!stream_arg(context, args, argc, "flush", stream, error, status)) return status;
    if (stream->kind != StreamResource::Kind::Output || !stream->output) {
        error = "flush: stream is not open for writing";
        return Status::Error;
    }
    if (stream->std_stream) context.publish_output();
    stream->output->flush();
    if (!*stream->output) {
        error = "flush: output failure";
        if (context.host.error_code) *context.host.error_code = "stream.flush_failed";
        return Status::Recoverable;
    }
    out = Value::null();
    return Status::Ok;
}

Status stream_close(const Context& context, const Value* args, std::uint32_t argc, Value& out, std::string& error) {
    std::shared_ptr<StreamResource> stream;
    Status status = Status::Ok;
    if (!stream_arg(context, args, argc, "close", stream, error, status)) {
        if (status == Status::Recoverable) {
            const HandleStatus h = handles::native_handle_close(context.handles, "close", args[0],
                                                                HandleKind::Stream, error);
            if (h == HandleStatus::Ok) { out = Value::null(); return Status::Ok; }
            return map_handle(h);
        }
        return status;
    }
    if (!no_args(argc, "close", error)) return Status::Error;
#if !(defined(NIFT_OUTPUT_ORDER_MUTANT) && NIFT_OUTPUT_ORDER_MUTANT == 4)  // test-only: no publish before close
    if (stream->open && stream->std_stream) context.publish_output();
#endif
    if (stream->open) {
        if (stream->output) {
            stream->output->flush();
            if (!*stream->output) {
                stream->output->close();
                stream->open = false;
                stream->closed = true;
                const HandleStatus closed = handles::native_handle_close(
                    context.handles, "close", args[0], HandleKind::Stream, error);
                (void)closed;  // the stream operation error is the primary result
                error = "close: output flush failed";
                if (context.host.error_code) *context.host.error_code = "stream.close_failed";
                return Status::Recoverable;
            }
            stream->output->close();
        }
        if (stream->input) stream->input->close();
        stream->open = false;
        stream->closed = true;
    }
    const HandleStatus h = handles::native_handle_close(context.handles, "close", args[0], HandleKind::Stream, error);
    if (h != HandleStatus::Ok) return map_handle(h);
    out = Value::null();
    return Status::Ok;
}

handles::CleanupOutcome cleanup_stream(handles::CleanupEvent& event) {
    auto stream = std::static_pointer_cast<StreamResource>(event.resource);
    if (stream && stream->open && stream->std_stream && stream->output) {
        // Output-order repair: legacy flushes an unclosed std-stream stream at process exit, after the program's
        // output and its error message; the runner releases it then (release_std_stream_tail).
        hold_std_stream(std::move(stream->output));
        stream->open = false;
        stream->closed = true;
        return handles::CleanupOutcome::completed();
    }
    if (stream && stream->open) {
        if (stream->output) {
            stream->output->flush();
            if (!*stream->output) {
                stream->output->close();
                stream->open = false;
                stream->closed = true;
                return handles::CleanupOutcome::failure("stream.close_failed", "close: output flush failed");
            }
            stream->output->close();
        }
        if (stream->input) stream->input->close();
        stream->open = false;
        stream->closed = true;
    }
    return handles::CleanupOutcome::completed();
}

} // namespace nift::rt::natives
