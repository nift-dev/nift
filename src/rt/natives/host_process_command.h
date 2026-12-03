#pragma once
// R2: first-class cmd() builder natives (construction, mutation and run).
#include "rt/natives/host_process.h"

namespace nift::rt::natives {

Status process_cmd(const Context&, const Value*, std::uint32_t, Value&, std::string&);
Status process_cmd_arg(const Context&, const Value*, std::uint32_t, Value&, std::string&);
Status process_cmd_spread(const Context&, const Value*, std::uint32_t, Value&, std::string&);
Status process_cmd_cwd(const Context&, const Value*, std::uint32_t, Value&, std::string&);
Status process_cmd_env(const Context&, const Value*, std::uint32_t, Value&, std::string&);
Status process_cmd_stdin(const Context&, const Value*, std::uint32_t, Value&, std::string&);
Status process_cmd_stdin_text(const Context&, const Value*, std::uint32_t, Value&, std::string&);
Status process_cmd_stdout(const Context&, const Value*, std::uint32_t, Value&, std::string&);
Status process_cmd_stderr(const Context&, const Value*, std::uint32_t, Value&, std::string&);
Status process_cmd_stderr_to_stdout(const Context&, const Value*, std::uint32_t, Value&, std::string&);
Status process_cmd_pipe(const Context&, const Value*, std::uint32_t, Value&, std::string&);
Status process_cmd_run(const Context&, const Value*, std::uint32_t, Value&, std::string&);

} // namespace nift::rt::natives
