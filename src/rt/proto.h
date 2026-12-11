#pragma once
// Compiled code of the Runtime 2.0 VM (CP11): immutable function prototypes
// (Proto) and the whole compiled unit (Program).
//
// A Proto is produced once by the compiler and never changed afterwards: its
// code, constant pool and register count are fixed, so one Proto can be
// shared by every activation (and, later, by isolates; architecture.md #2).
// `offsets` maps every instruction to the source byte offset it came from;
// it is only read on the cold error path.
#include "rt/opcodes.h"
#include "rt/value.h"
#include "rt/session_definition.h"
#include "rt/struct_type.h"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>
#include <utility>

namespace nift::rt {

// Why execution stopped before the end of the program (CP12: there is no
// replay; engine selection is final before the first instruction runs).
//   Error     a run-time error of the program, reported at the failing
//             expression (message, position, exit status 1): the VM reports
//             every run-time error the compiled subset can reach (the
//             compiler refuses constructs whose meaning it cannot fix).
//   Internal  an unexpected VM failure (bad opcode, broken invariant):
//             reported as such (exit 70), never disguised as a legacy run.
enum class StopReason : std::uint8_t { None, Error, Internal };
const char* stop_reason_name(StopReason reason);

// Instruction flags (Instr::flags). Evidence only: they never change what an
// instruction computes (CP12, D-018: one meaning in every context).
enum : std::uint8_t {
    kInstrLoopPath = 1u << 0,  // code legacy runs on its prepared (loop) evaluator: VM stats only
    kInstrCallMember = 1u << 1,  // CallValue through an object field: legacy member diagnostics
    kInstrLambdaExprBody = 1u << 2,  // Closure whose body is an expression (diagnostic prefix)
    kInstrReturnCall = 1u << 3,  // a call evaluated inside a return expression (legacy return: prefix)
    kInstrLambdaReturnOrigin = 1u << 5,  // expression lambda constructed by a textual return
    kInstrIndexKey = 1u << 4,  // an expression evaluated as an index key (legacy call-site diagnostics)
    kInstrGlobalTake = 1u << 6,  // SetGlobal that nulls a slot for an in-place update (C6)
    kInstrGlobalPut = 1u << 7,   // the paired put-back SetGlobal
    // On GetMember/Length: the read is legacy's return value, so its reached
    // error reports at the return statement with the return: prefixes. (Bit 6
    // is GlobalTake on the global opcodes; these two opcodes never use it.)
    kInstrReturnError = 1u << 6,
};

// Per-instruction note (cold): text used by error messages (an expression's
// source, a binding or function name).
struct Note {
    bool eval_nullable_error = false;  // cold nullable Error member diagnostic, CP19
    std::string text;
    bool session_inspection = false;
    bool session_numeric_return = false;  // cold SessionNumeric reporting only
    bool indexed_capture_call = false;  // expression-lambda index errors report at its invocation
    bool assign_path = false;  // GetIndex: a step of an assignment path (vm_element_path.h)
    bool deferred_raise = false;  // slot 3: an Undefined raise at a deferred site (legacy's caller return: prefixes)
    bool return_prefix = false;   // R8 dynamic struct errors inside a return: legacy's "return: " prefix
    // D-018c row 4: legacy evaluates loop call arguments textually (prepared
    // code uses the loop wording elsewhere); this note picks the right site.
    bool textual_index = false;
    // Entry-script run(): legacy's historical process-group/exec reporting.
    bool process_legacy = false;
    // Compiler-built read_val/inject environment object: internal values may be
    // stored even when they are non-shared handles; the evaluator omits them.
    bool internal_env = false;
};

class SourceMap;
struct Program;
struct Proto {
    const Proto* collection_entry = nullptr;  // owned by Program::protos
    bool collection_expression_view = false;
    std::string name;
    bool is_async = false;  // CP22: calling it spawns a task (fn[async], async lambdas)
    bool variadic = false;  // The last parameter receives a fresh array of trailing arguments.
    std::uint16_t nparams = 0;
    bool accepts_arity(std::uint16_t count) const { return variadic ? count >= nparams - 1 : count == nparams; }
    std::uint16_t nregs = 0;
    std::vector<Instr> code;
    std::vector<std::uint32_t> offsets;
    std::vector<Value> constants;
    // B3: the struct descriptors NewStruct instantiates (operand b indexes it).
    std::vector<std::shared_ptr<const StructType>> struct_types;
    std::vector<std::uint32_t> notes;  // parallel to code: index into note_table + 1, 0 = none
    std::vector<Note> note_table;
    const Note* note(std::size_t pc) const { return notes[pc] ? &note_table[notes[pc] - 1] : nullptr; }
    // Session metadata follows the existing execution fields.
    std::shared_ptr<const SourceMap> session_source;
    std::weak_ptr<const Program> session_owner;
    std::shared_ptr<const SessionDefinition> session_definition;
    std::shared_ptr<const std::vector<SessionCallFact>> session_call_facts;
    std::uint32_t session_returns = 0;                  // a KindSet
    std::vector<std::uint32_t> session_params;          // KindSets
    std::vector<std::uint16_t> session_param_types;
    std::vector<std::shared_ptr<const infer_detail::Ty>> session_parameter_shapes, session_capture_shapes;
};

// R8: one executable schema registration compiled into the unit. The
// registration instruction uses the name atom; this metadata lets an isolate
// seed the same recipes in its cloned Program without replaying source.
struct StructMethodRegistration {
    std::string name;
    std::uint16_t proto = 0;  // the method's proto slot (hidden `this` first)
    bool priv = false;
};
struct StructRegistration {
    std::string name;
    std::shared_ptr<const StructType> type;
    std::uint16_t factory_proto = 0;
    std::vector<StructMethodRegistration> methods;
};
struct Program {
    bool has_collection_boundaries = false;
    bool has_coroutines = false;  // CP22: some proto is async (the VM creates its scheduler)
    std::vector<std::unique_ptr<Proto>> protos;  // protos[0] is the top-level program
    std::vector<StructRegistration> struct_registrations;
    const Proto& main() const { return *protos.front(); }
};

std::string disassemble(const Program& program);

} // namespace nift::rt
