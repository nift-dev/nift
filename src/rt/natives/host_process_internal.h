#pragma once
// R2: helpers shared by the direct run() natives (host_process.cpp) and the
// first-class cmd() builder natives (host_process_command.cpp).
#include "rt/natives/builtin.h"
#include "rt/host/process.h"

#include <memory>
#include <string>
#include <vector>

namespace nift::rt::host { struct CommandResource; }

namespace nift::rt::natives::process_detail {

Status map_handle(HandleStatus status);
Status redirect_path(const Context& context, std::string_view builtin, std::string_view spelling,
                     std::string& target, std::string& error);
Status append_argv(const Context& context, const Value& value, bool command, std::vector<std::string>& out,
                   std::string& error);
Status collect_argv(const Context& context, const Value* args, std::uint32_t argc, bool command,
                    std::vector<std::string>& out, std::string& error);
Status run_request(const Context& context, host::SpawnRequest request, bool legacy, Value& out, std::string& error);
Status command_resource(const Context& context, const Value* args, std::uint32_t argc, std::string_view builtin,
                        std::shared_ptr<host::CommandResource>& out, std::string& error);

} // namespace nift::rt::natives::process_detail
