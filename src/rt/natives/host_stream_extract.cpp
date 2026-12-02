#include "rt/natives/host_stream_extract.h"
#include "rt/read_value_eval.h"
// rt-lint: cold-file bounded token extraction and value I/O from managed streams

#include "ReadLimit.h"
#include "rt/literal.h"
#include "rt/natives/format_methods.h"
#include "rt/natives/host_file_handles_internal.h"
#include "rt/natives/host_stream_handles.h"
#include "rt/natives/support.h"

#include <cctype>
#include <cmath>
#include <cstdlib>

namespace nift::rt::natives {

using host_handle_detail::StreamResource;

namespace {

Status limit_status(const Context& context, std::string message, std::string& error) {
    error = std::move(message);
    if (context.host.error_code) *context.host.error_code = "limit.exceeded";
    return Status::Limit;
}

Status stream_read_failure(const Context& context, std::string_view operation, std::string& error) {
    error = std::string(operation) + ": input failure";
    if (context.host.error_code) *context.host.error_code = "stream.read_failed";
    return Status::Recoverable;
}

Status invalid_setting(const Context& context, const nift::readlimit::Setting& setting, std::string_view operation,
                       std::string& error) {
    error = nift::readlimit::invalid_message(std::string(operation), setting);
    if (context.host.error_code) *context.host.error_code = "runtime.invalid_argument";
    return Status::Error;
}

// The value token of read_val: quoted/top-level strings, arrays and objects are
// scanned with quote/escape/bracket awareness; any other token ends at
// whitespace. The delimiter is left for the next read (legacy peek loop).
Status read_stream_value_token(const Context& context, StreamResource& stream, std::string& token, bool& eof,
                               std::string& error) {
    auto& input = *stream.input;
    if (input.bad()) return stream_read_failure(context, "read_val", error);
    input >> std::ws;
    if (input.bad()) return stream_read_failure(context, "read_val", error);
    if (input.peek() == std::char_traits<char>::eof()) {
        if (input.bad()) return stream_read_failure(context, "read_val", error);
        eof = true;
        return Status::Ok;
    }
    const auto setting = nift::readlimit::current();
    if (!setting.valid) return invalid_setting(context, setting, "read_val", error);
    const std::uint64_t limit = setting.bytes;
    const auto too_long = [&] {
        return limit_status(context,
                            nift::readlimit::exceeded_message("read_val",
                                "a value in " + stream.path.generic_string(), limit), error);
    };
    const char first = static_cast<char>(input.peek());
    if (first == '"' || first == '[' || first == '{') {
        const char close = first == '[' ? ']' : first == '{' ? '}' : '"';
        std::uint64_t depth = 0;
        bool quoted = false, escaped = false;
        char c = 0;
        while (input.get(c)) {
            if (token.size() >= limit) return too_long();
            if (!nift::readlimit::append_bounded(token, c, limit)) return too_long();
            if (first == '"') {
                if (escaped) { escaped = false; continue; }
                if (c == '\\') { escaped = true; continue; }
                if (token.size() > 1 && c == '"') break;
            } else {
                if (quoted) {
                    if (escaped) escaped = false;
                    else if (c == '\\') escaped = true;
                    else if (c == '"') quoted = false;
                } else if (c == '"') quoted = true;
                else if (c == first) ++depth;
                else if (c == close && --depth == 0) break;
            }
        }
    } else {
        while (input.peek() != std::char_traits<char>::eof()) {
            if (std::isspace(static_cast<unsigned char>(input.peek()))) break;
            if (token.size() >= limit) return too_long();
            char c = 0;
            if (!input.get(c)) break;
            if (!nift::readlimit::append_bounded(token, c, limit)) return too_long();
        }
    }
    if (input.bad()) return stream_read_failure(context, "read_val", error);
    eof = token.empty();
    return Status::Ok;
}

Status write_stream_text(const Context& context, const std::shared_ptr<StreamResource>& stream,
                         std::string_view data, std::string_view operation, std::string& error) {
    if (stream->std_stream) context.publish_output();
    stream->output->write(data.data(), static_cast<std::streamsize>(data.size()));
    if (!*stream->output) {
        error = std::string(operation) + ": output failure";
        if (context.host.error_code) *context.host.error_code = "stream.write_failed";
        return Status::Recoverable;
    }
    return Status::Ok;
}

bool parse_extraction_scalar(std::string_view token, Value& out, std::string& error) {
    if (token == "true") { out = Value::boolean(true); return true; }
    if (token == "false") { out = Value::boolean(false); return true; }
    if (token == "null") { out = Value::null(); return true; }
    if (decode_number_literal(token, out)) return true;
    // Legacy scalar_literal's strtod fallback accepts spellings such as `.5`
    // or `01` that decode_number_literal rejects as literals.
    const std::string text(token);
    char* end = nullptr;
    const double number = std::strtod(text.c_str(), &end);
    if (end && end != text.c_str() && *end == '\0' && std::isfinite(number)) {
        out = Value::number(number);
        return true;
    }
    error = "extraction conversion failed: " + text;
    return false;
}

} // namespace

Status stream_extract_value(const Context& context, const Value* args, std::uint32_t argc, Value& out,
                            std::string& error) {
    if (argc != 2) {
        error = "extraction: invalid destination";
        return Status::Internal;
    }
    const Value& destination = args[1];
    if (!destination.is(Kind::String) && !destination.is_number() && !destination.is(Kind::Bool)) {
        error = "extraction destination type is not supported";
        return Status::Error;
    }

    std::shared_ptr<StreamResource> stream;
    Status status = Status::Ok;
    if (!host_handle_detail::stream_arg(context, args, argc, "extraction", stream, error, status)) {
        if (status != Status::Recoverable) return status;
        if (context.host.error_code) context.host.error_code->clear();
        error = "stream is closed or invalid";
        return Status::Error;
    }
    if (!stream->open) {
        error = "stream is closed or invalid";
        return Status::Error;
    }
    if (stream->kind != StreamResource::Kind::Input || !stream->input) {
        error = "extraction requires an input stream";
        return Status::Error;
    }

    auto& input = *stream->input;
    if (input.bad()) return stream_read_failure(context, "extraction", error);
    input >> std::ws;
    if (input.bad()) return stream_read_failure(context, "extraction", error);
    if (input.peek() == std::char_traits<char>::eof()) {
        if (input.bad()) return stream_read_failure(context, "extraction", error);
        out = destination;  // EOF: the destination is unchanged.
        return Status::Ok;
    }

    const auto setting = nift::readlimit::current();
    if (!setting.valid) return invalid_setting(context, setting, "extraction", error);
    const std::uint64_t limit = setting.bytes;
    BudgetedText token(context);
    char c = 0;
    while (input.get(c)) {
        if (std::isspace(static_cast<unsigned char>(c))) break;
        if (token.size() >= limit)
            return limit_status(context,
                                nift::readlimit::exceeded_message("extraction",
                                    "a token of " + stream->path.generic_string(), limit), error);
        if (token.size() == token.capacity() &&
            !token.reserve(static_cast<std::size_t>(nift::readlimit::growth_target(
                token.capacity(), token.size() + 1, limit, nift::readlimit::kChunk))))
            return limit_status(context, "extraction: token exceeds the memory budget", error);
        if (!token.append(std::string_view(&c, 1)))
            return limit_status(context, "extraction: token exceeds the memory budget", error);
    }
    if (input.bad()) return stream_read_failure(context, "extraction", error);
    if (token.size() == 0) {
        out = destination;
        return Status::Ok;
    }
    std::string text = token.take();
    if (destination.is(Kind::String)) {
        if (!reserve_result(context, text.capacity()))
            return limit_status(context, "extraction: token exceeds the memory budget", error);
        out = make_string(std::move(text));
        return Status::Ok;
    }
    Value parsed;
    if (!parse_extraction_scalar(text, parsed, error)) return Status::Error;
    if (destination.is_number()) {
        if (!parsed.is_number()) {
            error = "extraction conversion failed: " + text;
            return Status::Error;
        }
        out = std::move(parsed);
        return Status::Ok;
    }
    if (!parsed.is(Kind::Bool)) {
        error = "extraction conversion failed: " + text;
        return Status::Error;
    }
    out = std::move(parsed);
    return Status::Ok;
}

Status stream_read_val(const Context& context, const Value* args, std::uint32_t argc, Value& out,
                       std::string& error) {
    std::shared_ptr<StreamResource> stream;
    Status status = Status::Ok;
    if (!host_handle_detail::stream_arg(context, args, argc, "read_val", stream, error, status)) return status;
    if (argc != 1 && argc != 2) { error = "read_val: expected no arguments"; return Status::Error; }
    if (!stream->open || stream->kind != StreamResource::Kind::Input || !stream->input) {
        error = "read_val: expected input stream and no arguments";
        return Status::Error;
    }
    std::string token;
    bool eof = false;
    status = read_stream_value_token(context, *stream, token, eof, error);
    if (status != Status::Ok) return status;
    if (eof) { out = Value::null(); return Status::Ok; }
    const Value* environment = argc == 2 && args[1].is(Kind::Object) ? &args[1] : nullptr;
    return eval_read_token(context, token, environment, out, error);
}

Status stream_write_val(const Context& context, const Value* args, std::uint32_t argc, Value& out,
                        std::string& error) {
    std::shared_ptr<StreamResource> stream;
    Status status = Status::Ok;
    if (!host_handle_detail::stream_arg(context, args, argc, "write_val", stream, error, status)) return status;
    if (argc != 2) { error = "write_val: expected one value"; return Status::Error; }
    if (!stream->open || stream->kind != StreamResource::Kind::Output || !stream->output) {
        error = "write_val: expected one value on output stream";
        return Status::Error;
    }
    std::string serialized;
    bool internal = false;
    if (!serialize_value(args[1], serialized, error, internal))
        return internal ? Status::Internal : Status::Error;
    serialized.push_back('\n');
    if (!reserve_result(context, serialized.capacity())) return Status::Memory;
    status = write_stream_text(context, stream, serialized, "write_val", error);
    if (status != Status::Ok) return status;
    out = Value::null();
    return Status::Ok;
}

Status stream_insert(const Context& context, const Value* args, std::uint32_t argc, Value& out,
                     std::string& error) {
    if (argc != 2) { error = "write: expected one value"; return Status::Error; }
    Status status = stream_write(context, args, argc, out, error);
    if (status != Status::Ok) return status;
    out = args[0];  // legacy insertion evaluates to the stream
    return Status::Ok;
}

} // namespace nift::rt::natives
