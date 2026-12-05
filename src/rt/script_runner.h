#pragma once
// Execution of whole script programs on the Runtime 2.0 VM (CP11; VM by
// default since the VM-default policy).
//
// Environment:
//   NIFT_VM unset (default)  the VM is required: as NIFT_VM=require. Any value
//                    other than those listed here (the empty one included) is
//                    a configuration error (vm_mode_configuration_error).
//                    An unsupported program is refused before anything runs,
//                    with one diagnostic on stderr (location, feature, refusal
//                    reason, the NIFT_VM=0 instruction, the issue tracker;
//                    rt/refusal_text.h) and exit status 1. No legacy fallback.
//   NIFT_VM=0        explicit legacy interpreter (compatibility escape hatch):
//                    nothing here runs and nift behaves exactly as before.
//   NIFT_VM=1        compile and run eligible scripts on the VM; everything
//                    else (parse errors, Opaque nodes, unsupported constructs)
//                    runs on the legacy engine unchanged. The choice is made
//                    before anything executes and is final (CP12, D-013): a
//                    unit runs entirely on one engine, exactly once; program
//                    errors on the VM are reported by the VM as legacy would.
//   NIFT_VM=require  as 1, but never use the legacy engine: an ineligible
//                    script is reported as an error (identical to the default).
//   NIFT_VM=classify test tooling: parse and compile only, report the outcome
//                    (`compiled` or `fallback`, NIFT_VM_STATS) and exit 0
//                    without running the script on either engine.
//   NIFT_VM=classify-all  as classify, and the statistics line also lists every
//                    refusal reason the unit would hit (`reasons`, CP12 phase B
//                    inventory, rt/refusal_inventory.h); outcome and reason
//                    are classify's. Nothing executes. Expression entry uses
//                    the same compiler with expression-unit adaptation.
//   NIFT_VM_FLUSH=<bytes>  test-only: the output streaming threshold (64 KiB).
//   An unexpected VM failure (internal error, std::bad_alloc, any C++
//   exception) is reported as "NIFT_VM internal failure" with exit status 70;
//   it is never disguised as a legacy run.
//   NIFT_VM_STATS=1  one JSON line on stderr per script: outcome, fallback
//                    reason, parse/compile/execute microseconds, how often the
//                    unit executed on each engine (vm_executions,
//                    legacy_executions: 0 or 1, never both).
//   NIFT_VM_STATS=<path>  the same line appended to <path> instead.
//   NIFT_VM_DUMP=1   the compiled bytecode on stderr.
// Only NIFT_VM=0 bypasses this file (the legacy interpreter).
#include "RuntimeValue.h"

#include <filesystem>
#include <string>
#include <vector>

namespace nift::rt {

namespace host { struct HostCallEnv; }

enum class VmMode { Off, On, Require, Classify, ClassifyAll };
VmMode vm_mode_from_environment();
// Empty when NIFT_VM is unset or one of the accepted values (require, 0, 1,
// classify, classify-all); otherwise the configuration error naming the value
// and the accepted values. The CLI checks it before any scripting entry point
// runs anything (file, -e/-c, stdin, eval, the REPL/-i, with any --platform).
std::string vm_mode_configuration_error();

// Returns true when the script was handled here (its exit status in
// `exit_code`); false when the caller must run it on the legacy engine.
// `source` is the program text after shebang removal; `source_path` is the
// path legacy diagnostics name. `command`/`arguments` are the script
// invocation bindings `cmd`/`args`, exactly as legacy installs them
// (Parser::set_script_invocation; rt/session_invocation.h).
// `host_env` is an optional runner/build context (observer, path policy and
// write guard). Null keeps the ordinary standalone-script Host context.
bool run_script_on_vm(const std::string& source, const std::filesystem::path& source_path,
                      const std::string& command, const std::vector<std::string>& arguments, int& exit_code,
                      const host::HostCallEnv* host_env = nullptr);

// eval entry: true means selected/handled here; false means the caller must
// evaluate the untouched expression on legacy. A VM failure never retries.
// Execution success fills value. Classification never executes or fills value.
// A handled failure sets exit_code; runtime expression errors also fill error.
// `json`: `nift eval --json` (review L1: its output is unchanged by B4: a
// function is its tag string, an atomic not serializable).
bool eval_expression_on_vm(const std::string& source, nift::RuntimeValue& value,
                           std::string& error, int& exit_code, bool json = false);

} // namespace nift::rt
