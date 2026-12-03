// R1: validation for sequential native arguments.
//
// The compiler evaluates one source argument, calls this checker for it, and
// only then evaluates the next argument. Checking is pure (it never mutates
// the value or performs host I/O); the real native still runs afterwards with
// the same, now validated, values.
#include "rt/natives/native_contract.h"

#include "rt/aggregate.h"
#include "rt/natives/host_file_handles_internal.h"
#include "rt/natives/support.h"
#include "rt/number.h"
#include "rt/string.h"

namespace nift::rt::natives {

namespace {

using host_handle_detail::FileResource;
using host_handle_detail::resource_arg;

std::string_view operation_name(BuiltinId id) {
    switch (id) {
        case BuiltinId::FileInsert: return "insert";
        case BuiltinId::FileInsertBefore: return "insert_before";
        case BuiltinId::FileInsertAfter: return "insert_after";
        case BuiltinId::FileReplace: return "replace";
        case BuiltinId::FileReplaceOnce: return "replace_once";
        default: return "file";
    }
}

bool file_edit(BuiltinId id) {
    return id == BuiltinId::FileInsert || id == BuiltinId::FileInsertBefore ||
           id == BuiltinId::FileInsertAfter || id == BuiltinId::FileReplace ||
           id == BuiltinId::FileReplaceOnce;
}

Status check_file_receiver(const Context& context, const Value& receiver, BuiltinId id, std::string& error) {
    const std::string_view name = operation_name(id);
    std::shared_ptr<FileResource> file;
    Status status = Status::Ok;
    Value argv[1] = {receiver};
    if (!resource_arg(context, argv, 1, name, file, error, status)) return status;
    if (!file->open) return fail(error, std::string(name) + ": file is not open");
    if (file->mode.size() == 1 && file->mode[0] == 'r')
        return fail(error, std::string(name) + ": file is not open for writing");
    return Status::Ok;
}

Status check_file_argument(const Context& context, const Value& receiver, BuiltinId id, std::uint32_t index,
                           const Value& value, std::string& error) {
    const std::string_view name = operation_name(id);
    if (index == 0 && id == BuiltinId::FileInsert) {
        std::size_t position = 0;
        std::shared_ptr<FileResource> file;
        Status status = Status::Ok;
        Value argv[1] = {receiver};
        if (!resource_arg(context, argv, 1, name, file, error, status)) return status;
        if (!number_to_size(value, position) || position > file->working.size())
            return fail(error, "insert: invalid byte position or text");
        return Status::Ok;
    }
    if (!value.is(Kind::String))
        return fail(error, id == BuiltinId::FileInsert ? "insert: invalid byte position or text"
                                                       : std::string(name) + ": expected string argument");
    return Status::Ok;
}

} // namespace

Status check_native_argument(const Context& context, const Value& receiver, BuiltinId id, std::uint32_t index,
                             const Value& value, std::string& error) {
    if (index == kReceiverArg) {
        return file_edit(id) ? check_file_receiver(context, receiver, id, error) : Status::Ok;
    }
    if (file_edit(id)) return check_file_argument(context, receiver, id, index, value, error);
    switch (id) {
        case BuiltinId::FnRange: {
            std::int64_t converted = 0;
            if (!value.is_number() || !number_to_i64(value, converted))
                return fail(error, "range: arguments must be signed 64-bit integers");
            return Status::Ok;
        }
        case BuiltinId::StrSubstr: {
            std::size_t converted = 0;
            if (!number_to_size(value, converted))
                return fail(error, index == 0 ? "substr: invalid pos" : "substr: invalid length");
            return Status::Ok;
        }
        case BuiltinId::ArrSlice:
        case BuiltinId::BytesSlice: {
            std::size_t converted = 0;
            if (!number_to_size(value, converted))
                return fail(error, index == 0 ? "slice: invalid start" : "slice: invalid end");
            return Status::Ok;
        }
        case BuiltinId::HostSetenv:
            if (!value.is(Kind::String)) return fail(error, "setenv: expected string path");
            return Status::Ok;
        case BuiltinId::HostUnsetenv:
            if (!value.is(Kind::String)) return fail(error, "unsetenv: expected string path");
            return Status::Ok;
        case BuiltinId::FnMinify:
            if (index == 0) {
                if (!value.is(Kind::String)) return fail(error, "minify: source or path must be a string");
                return Status::Ok;
            }
            if (value.is(Kind::String)) return Status::Ok;
            if (value.is(Kind::Object)) {
                if (const Value* format = object_find(value, atom("format"))) {
                    if (!format->is(Kind::String)) return fail(error, "minify: format must be a string");
                }
                return Status::Ok;
            }
            return fail(error, "minify: second argument must be a format string or options object");
        default:
            return Status::Ok;
    }
}

Status native_family_check(const Context&, const Value* args, std::uint32_t argc, Value& out,
                           std::string& error) {
    if (argc != 2 || !args[1].is(Kind::Int)) return fail(error, "native family check: bad arguments");
    const auto family = static_cast<Receiver>(args[1].as_int());
    out = Value::boolean(receiver_of(args[0]) == family);
    return Status::Ok;
}

Status native_arg_check(const Context& context, const Value* args, std::uint32_t argc, Value& out,
                        std::string& error) {
    if (argc != 4) return fail(error, "native argument check: bad arity");
    const std::int64_t id = args[2].is(Kind::Int) ? args[2].as_int() : -1;
    const std::int64_t index = args[3].is(Kind::Int) ? args[3].as_int() : -1;
    if (id < 0 || id >= static_cast<std::int64_t>(BuiltinId::Count) || index < -1)
        return Status::Internal;
    const Status status = check_native_argument(
        context, args[0], static_cast<BuiltinId>(id),
        index < 0 ? kReceiverArg : static_cast<std::uint32_t>(index), args[1], error);
    out = Value::null();
    return status;
}

} // namespace nift::rt::natives
