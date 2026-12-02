#include "rt/natives/host_free_read.h"
// rt-lint: cold-file free read() from standard input, bounded

#include "ReadLimit.h"
#include "rt/natives/support.h"

#include <iostream>

namespace nift::rt::natives {

Status free_read(const Context& context, const Value* args, std::uint32_t argc, Value& out,
                 std::string& error) {
    (void)args;
    if (argc != 0) { error = "read: expected no arguments"; return Status::Error; }
    const nift::readlimit::Setting setting = nift::readlimit::current();
    if (!setting.valid) {
        error = nift::readlimit::invalid_message("read", setting);
        if (context.host.error_code) *context.host.error_code = "runtime.invalid_argument";
        return Status::Error;
    }
    const std::uint64_t limit = setting.bytes;
    std::string line;
    bool extracted = false;
    bool limited = false;
    if (std::cin.good()) {
        std::streambuf* buffer = std::cin.rdbuf();
        try {
            for (;;) {
                const auto next = buffer->sbumpc();
                if (next == std::char_traits<char>::eof()) {
                    std::cin.setstate(std::ios::eofbit);
                    break;
                }
                extracted = true;
                const char c = std::char_traits<char>::to_char_type(next);
                if (c == '\n') break;
                if (line.size() >= limit) { limited = true; break; }
                if (!nift::readlimit::append_bounded(line, c, limit)) { limited = true; break; }
            }
        } catch (...) {
            std::cin.clear(std::cin.rdstate() | std::ios::badbit);
            error = "read: input failure";
            return Status::Error;
        }
    }
    if (limited) {
        std::string().swap(line);
        error = nift::readlimit::exceeded_message("read", "a line of standard input", limit);
        if (context.host.error_code) *context.host.error_code = "limit.exceeded";
        return Status::Limit;
    }
    if (!extracted) {
        std::cin.setstate(std::ios::failbit);
        if (std::cin.eof()) {
            std::cin.clear();
            out = Value::null();
            return Status::Ok;
        }
        error = "read: input failure";
        return Status::Error;
    }
    if (!reserve_result(context, line.capacity())) return Status::Memory;
    out = make_string(std::move(line));
    return Status::Ok;
}


} // namespace nift::rt::natives
