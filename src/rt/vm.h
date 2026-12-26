#pragma once
// The Runtime 2.0 register VM (CP11): executes a compiled Program.
// Frames live on a heap frame stack (std::vector<Frame>) and registers on a
// heap register stack; a Nift-to-Nift call pushes a frame and continues in
// the same dispatch loop, so calls never recurse on the C++ stack
// (architecture.md #4). A callee's registers start at the caller's argument
// window (arguments are passed without copying). Recursion depth is a frame
// budget (semantics.md "Recursion", approved change D-001).
// CP12: a run either completes or stops with a program error that the VM
// reports itself (legacy's message format, the position of the failing
// expression, exit status 1; D-018c), or with an internal failure (exit 70). Nothing is ever re-run
// on the legacy engine: the engine was selected before the first
// instruction. Output is streamed: the buffer is handed to `flush` whenever
// it grows past `flush_threshold` (default 0: every print, as legacy) and at the end of the run.
// Recursion (D-001#4): the frame budget replaces legacy's 64-frame limit; it stops with the error
// depth exceeded: <function>" (legacy fails the same program at depth 64
// with that error family).
// Memory (review R1, round 2 R5): the register stack is bounded
// (`max_registers`) and the whole run is bounded by `heap_budget`: the exact
// live rt heap of the isolate (rt/heap_account.h: every string, array,
// object, ... however deeply nested, counted when created or resized) plus
// the register and frame stacks. It is checked after every instruction that
// can allocate (all on slow paths) and when the stacks grow. Exceeding it
// deeper than legacy's 64 frames is the recursion error above; at a depth
// legacy also reaches it is an Internal failure (exit 70).
#include "rt/handles/table.h"
#include "rt/heap_account.h"
#include "rt/transfer_heap.h"
#include "Diagnostic.h"
#include "rt/proto.h"
#include "rt/vm_struct_recipe.h"
#include "rt/source_map.h"
#include "rt/mutation.h"
#include "rt/value_cycle.h"
#include "rt/vm_sort_protection.h"
#include "rt/vm_ops.h"
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>
namespace nift::rt {
class ParallelRuntime;
struct ParallelOutput;
struct ParallelTaskRecord;
struct ParallelWait;
class ProgramTransferMap;
class TransferProtoMap;
namespace host { struct HostCallEnv; struct Environment; }
// Per-invocation output state for compiled template control blocks. Holds only
// output offsets and indentation strings; destroyed with the invocation.
struct TemplateOutputState {
    struct BlockFrame { std::size_t offset = 0; std::string indent; };
    struct LoopFrame { std::string indent; bool first = true; };
    std::vector<BlockFrame> blocks;
    std::vector<LoopFrame> loops;
};
inline constexpr std::size_t kMaxEvidenceLines = 4096;
// Legacy limit of nested user-callable frames (ParserHelpers.cpp kMaxCallableDepth).
inline constexpr std::size_t kLegacyMaxDepth = 64;
struct VmOptions {
    static constexpr std::size_t kDefaultHeapBudget = std::size_t(1) << 30;
    std::size_t max_frames = 100000;
    std::size_t max_registers = std::size_t(16) << 20;      // 16M values, 256 MiB
    std::size_t heap_budget = kDefaultHeapBudget;  // live rt heap + register and frame stacks (bytes)
    std::size_t flush_threshold = 0;  // legacy flushes each print; persistent workloads depend on it
    // Called past flush_threshold and at the end; null keeps everything buffered.
    void (*flush)(std::string& output, void* context) = nullptr;
    void* flush_context = nullptr;
    // CP13B: origins for Error values. Null is allowed for runs that cannot
    // raise an Error; an origin requested without a map is an internal stop.
    const SourceMap* source_map = nullptr;
    // Optional owned result capture (CP19 expression entry). Cold TopReturn path
    // only; the caller keeps the Value and callable Program alive.
    Value* return_value = nullptr;
    std::vector<Value>* session_globals = nullptr;  // stable cells/types, owned by the session
    // CP24: shared template-variable slots for a template invocation graph.
    std::vector<Value>* template_globals = nullptr;
    // CP22: append top-level return before remaining tasks; embedders use return_text.
    bool return_in_output = false;
    // CP23: capture TopReturn without rendering; the task wrapper transfers it.
    bool return_value_only = false;
    // CP23: cooperative CP22 path (no OS workers); CLI reads NIFT_VM_COOPERATIVE_THREADS.
    bool cooperative_tasks = false;
    // CP23: bounded worker admission shared by nested isolates; null cooperatively.
    std::shared_ptr<ParallelRuntime> parallel;
    std::shared_ptr<ParallelOutput> parallel_output;
    // CP23: the worker task record for cooperative cancellation; null in the parent.
    std::shared_ptr<ParallelTaskRecord> current_task;
    // CP23: isolate-family wait state; cancellation wakes every blocked await/join.
    std::shared_ptr<ParallelWait> parallel_wait;
    // Keeps an isolate's cloned Program alive while its worker tasks run.
    std::shared_ptr<const Program> program_keepalive;
    // CP23: canonical wire map of the clone (root proto indices at every depth).
    std::shared_ptr<const TransferProtoMap> transfer_map;
    const host::HostCallEnv* host_env = nullptr;
    // CP24: immutable invocation strings, never code/cache state. Borrowed
    // until the VM (including its stack/unwind state) has been destroyed.
    const std::vector<std::string>* template_values = nullptr;
    const host::Environment* environment = nullptr;
    TemplateOutputState* template_output = nullptr;
    // CP24 lazy child-template insertion: when set, TemplateInsert resolves
    // the slot at execution time (preserving lexical host-observation order).
    const char* (*template_insert)(void* context, std::uint16_t slot, std::string* text) = nullptr;
    void* template_insert_context = nullptr;
    const std::vector<std::uint8_t>* global_ready_seed = nullptr;
    std::vector<std::uint64_t> registered_struct_versions;  // R8: schemas at task spawn time
    const std::vector<const void*>* unsafe_callable_codes = nullptr;
    std::vector<const void*>* caller_owned_containers = nullptr;
    const std::vector<Value>* injection_roots = nullptr;
};
struct VmResult {
    bool host_fault = false;  // independent session job cleanup/terminal failure
    std::string host_fault_message;
    // Cold uncaught-report context; never applied to a caught Error.
    std::vector<nift::detail::DiagnosticFrame> diagnostic_frames;
    StopReason reason = StopReason::None;  // None: the program completed
    std::string message;                   // legacy's message (Error) or the failure (Internal)
    std::uint32_t offset = 0;              // source offset of the failing expression
    // Offset of main's active instruction at the stop (its call inside a callee).
    std::uint32_t main_offset = 0;
    bool returned = false;                 // the script ended with `return value`
    std::string return_text;               // rendering of that value
    bool beyond_legacy_depth = false;      // the call depth exceeded legacy's 64 frames
    // Evidence for the D-018 difference policies (never a change of
    // behaviour): arithmetic that met a number legacy calls large (or went
    // out of range), how much of it ran in code legacy runs on its prepared
    // (loop) evaluator, and whether the error did.
    std::uint64_t large_numbers = 0;
    std::uint64_t large_in_loop_path = 0;
    bool error_in_loop_path = false;
    // Per-line evidence (review CP12 round 1, D4): for each such operation in
    // loop-evaluator code, the index of the output line printed next (the
    // number of lines printed before it), deduplicated; `derived_lines` only
    // those with a large operand. Capped at kMaxEvidenceLines entries each
    // (evidence_truncated: later lines are unattributed).
    std::vector<std::uint64_t> large_lines;
    std::vector<std::uint64_t> derived_lines;
    bool evidence_truncated = false;
    std::uint64_t output_lines = 0;  // newlines printed by the program
    std::size_t heap_peak = 0;       // peak live rt heap seen by budget checks (test evidence)
    std::size_t heap_live = 0;       // live rt heap when the run stopped
    std::string code;        // the stop's diagnostic code when it has a specific one (Fault::code)
    bool catchable = false;  // legacy raises it as a catchable Error
    // CP13B Q5: origin of an uncaught Error, copied out for lifetime safety.
    bool error_origin = false;
    std::string origin_source;
    std::uint32_t origin_line = 0, origin_column = 0;
    bool return_inspection = false;
    SourceOrigin report_origin;  // cold session diagnostics; separate from the Error payload
    std::string statement_text;  // buffered REPL presentation, discarded on failure
    // CP22 coroutine statistics (`coro` false for programs without async code).
    bool coro = false;
    std::uint64_t coro_spawned = 0, coro_switches = 0, coro_preemptions = 0, coro_wakeups = 0;
    std::size_t coro_live_peak = 0;
};
// The stop's reason, message, code and catchability.
inline void fault_into(VmResult& result, const Fault& fault) {
    result.reason = fault.reason;
    result.message = fault.message;
    result.code = fault.code;
    result.catchable = fault.catchable;
}
class Vm {
public:
    Vm(const Program& program, VmOptions options = VmOptions());
    ~Vm();
    Vm(const Vm&) = delete;
    Vm& operator=(const Vm&) = delete;
    VmResult finish_session_resources(bool cancelled = false);
    VmResult run(std::string& output);  // releases every sort protection on any exit (B2, owner E)
    VmResult run_session_unit(const Program& unit, const std::vector<const Proto*>& linked, std::string& output);
    void clear_session_execution();
    void retire_session_slots(const std::vector<std::uint16_t>& slots);
    friend class VmInPlace;  // tooling review F3: the in-place key's Vm owners (rt/vm_in_place.h)
    // CP23: the value of the last TopReturn, kept in this VM's heap until the
    // caller releases it (ideally after encoding it with TransferGraph on the
    // same thread). Never a raw value passed to another isolate.
    bool has_return_value() const noexcept { return has_return_value_; }
    const Value* return_value() const noexcept { return has_return_value_ ? &return_value_ : nullptr; }
    Value take_return_value() noexcept {
        has_return_value_ = false;
        return std::move(return_value_);
    }
    // CP23: the original Value of an uncaught catchable Error of this run, for
    // encoding it through TransferGraph before this Vm is destroyed.
    bool has_uncaught_error() const noexcept { return has_uncaught_error_; }
    Value take_uncaught_error() noexcept {
        has_uncaught_error_ = false;
        return std::move(uncaught_error_);
    }

    // B2 (owner E, rt/vm_sort_protection.h), for tests: this VM's protected receivers; process-wide counts.
    std::size_t sort_protections() const noexcept { return sort_protection_.size(); }
    const Value* sort_protected(std::size_t k) const noexcept;
    static std::size_t live_sort_protections() noexcept;
    static std::size_t started_sort_protections() noexcept;
    // R8: the schema version currently registered under a name, if any.
    std::optional<std::uint64_t> registered_struct_version(std::string_view name) const;
    std::vector<std::uint64_t> registered_struct_versions() const;
    // CP22 coroutines (vm_coro.h): the scheduler of a program with async code.
    struct Coro;
    struct CoroDelete { void operator()(Coro* coro) const noexcept; };

private:
    TransferHeapBoundary transfer_heap_boundary_;
    Value& global_slot(std::size_t slot) {
        if (options_.template_globals) return options_.template_globals->at(slot);
        return options_.session_globals ? options_.session_globals->at(slot) : stack_[slot];
    }
    struct Frame {
        const Instr* ret = nullptr;
        std::size_t base = 0;
        const Proto* proto = nullptr;
        const FunctionObject* closure = nullptr;
        bool return_call = false;
    };
    struct Handler {
        std::size_t frame_depth = 0;
        std::size_t base = 0;
        const Proto* proto = nullptr;
        std::uint32_t catch_pc = 0;
        std::uint16_t catch_reg = 0;
        std::uint16_t reg_top = 0;
    };
    bool reserve_registers(std::size_t needed);
    void register_struct_recipe(std::string_view name, const std::shared_ptr<const StructType>& type,
                                const Proto* factory, std::shared_ptr<const Program> owner,
                                const std::vector<StructMethodRegistration>* methods);
    void seed_registered_structs();
    void prune_struct_recipes();
    void open_handle_runtime();
    void complete_run(VmResult& result);
    void close_handle_runtime(VmResult& result, bool on_error = false);
    static void left_open_summary(const handles::CloseReport& close, VmResult& result);
    void abandon_unwound_handle(const Value& register_value);  // CP17 unwind release; follows dying cells
    void abandon_unwound_values(const std::vector<Value*>& roots);
    void abandon_session_task_handles(std::vector<Value>& values);  // D-056 session task handles
    // The source offset of main's active call (vm_frames.cpp); `own` when main
    // itself stopped.
    std::uint32_t main_offset(std::uint32_t own) const;
    std::uint32_t selector_offset(std::uint32_t own) const;
    bool frame_check(const Proto* callee, const char* error_name, Fault& fault);
#if defined(__GNUC__)
    __attribute__((noinline, cold))
#endif
    bool call_slow(const Proto* callee, const char* error_name, std::size_t callee_base, Fault& fault);
    bool cold(const Instr& in, const Proto* proto, const Note* note, Value* R, const Value* K,
              std::string& output, Fault& fault);
    // CP12C closure opcodes (vm_closure.cpp).
    bool op_load_function(const Instr& in, Value* R, Fault& fault);
    bool op_session_render(const Instr&, Value*, VmResult&, Fault&, const Proto*);
    bool op_top_return(const Instr& in, Value* R, VmResult& result, Fault& fault, const Proto* proto);
    void result_stats(VmResult& result);
    bool op_new_cell(const Instr& in, Value* R, Fault& fault, const Proto* proto);
    bool op_cell_cached(const Instr& in, Value* R, Fault& fault, const Proto* proto);
    bool op_cell_load(const Instr& in, Value* R, Fault& fault, const Note* note);
    bool op_cell_store(const Instr& in, Value* R, Fault& fault, const Proto* proto, std::int64_t text_type);
    bool op_closure(const Instr& in, Value* R, Fault& fault);
    bool op_get_upvalue(const Instr& in, Value* R, Fault& fault, const Note* note);
    bool op_get_upvalue_cell(const Instr& in, Value* R, Fault& fault);
    bool op_set_upvalue(const Instr& in, Value* R, Fault& fault, const Proto* proto, std::int64_t text_type);
    bool op_call(const Instr& in, Value*& R, const Value*& K, const Proto*& proto, std::size_t& base,
                 const Instr*& pc, Fault& fault);
    bool op_call_value(const Instr& in, Value*& R, const Value*& K, const Proto*& proto, std::size_t& base,
                       const Instr*& pc, Fault& fault);
    bool pack_variadic_args(const Proto& callee, std::uint16_t argc, Value* args, Fault& fault);
    bool op_undefined(const Instr& in, Fault& fault, const Proto* proto);
    bool op_get_global_checked(const Instr& in, Value* R, Fault& fault, const Proto* proto);
    void op_mark_global(const Instr& in);
    bool op_check_global(const Instr& in, Fault& fault, const Proto* proto);
    bool op_meta_global(const Instr& in, Value* R, Fault& fault, const Proto* proto);
    // CP13B: exception dispatch (vm_exception.cpp).
    bool unwind(Fault& fault, Value*& R, const Value*& K, const Proto*& proto, std::size_t& base, const Instr*& pc);
    bool pop_handlers_for_frame(std::size_t depth, Fault& fault);
    bool origin_at(const Proto* proto, std::uint32_t offset, SourceOrigin& out, Fault& fault) const;
    bool op_array_mutate(const Instr&, Value*, Fault&, const Proto*);
    bool op_keyed_mutate(const Instr&, Value*, Fault&, const Proto*);  // D-063 (vm_keyed.cpp)
    bool reserve_snapshot(std::size_t n, bool keyed, Fault& fault);  // D5 loop snapshots (vm_iter.cpp)
    // D-NEXT-refsem #4 (vm_keyed.cpp): true (and nothing stored) when storing
    // `stored` into the struct instance or collection `receiver` would close a
    // reference cycle; raises the catchable runtime.reference_cycle Error with
    // `legacy_text` when legacy refuses the same store, else the generic text.
    // D-NEXT-refsem #4: a store into a captured cell that would close a
    // reference cycle raises the catchable runtime.reference_cycle (the cell
    // keeps its value).
    bool refuse_cell_cycle(Fault& fault, const Proto* proto, const Instr& in, CellObject* cell, const Value& stored);
    // B1: a mutation protocol failure (rt/mutation.h) as the VM's stop: a
    // cycle is the catchable runtime.reference_cycle (legacy's text when the
    // stored value contains the receiver directly), a budget failure the
    // budget stop, anything else an ordinary error.
    bool mutation_failed(Fault& fault, const Proto* proto, const Instr& in, const mutation::Outcome& outcome,
                         const HeapObject* receiver, const Value& stored, const std::string& legacy_text);
    mutation::Env mutation_env(const Note* note) const;
    bool atomic_update_op(const Instr& in, Value* R, const Value* K, const Proto* proto, const Instr* pc,
                          Fault& fault);
    bool collection(const Instr&,Value*,Fault&,const Proto*);
    bool op_collection_sort(const Instr&, Value*, Fault&, const Proto*);
    bool op_collection_step(const Instr&, Value*, Fault&, const Proto*);
    bool op_collection_call(const Instr&, Value*&, const Value*&, const Proto*&, std::size_t&, const Instr*&, Fault&);
    bool op_try_begin(const Instr& in, std::size_t base, const Proto* proto, const Instr* pc, Fault& fault);
    bool op_try_end(const Instr& in, Fault& fault);
    bool op_throw(const Instr& in, Value* R, const Proto* proto, const Instr* pc, Fault& fault);
    bool op_error_new(const Instr& in, Value* R, Fault& fault);
    bool op_error_json(const Instr& in, Value* R, Fault& fault);
    bool handle_bail(Fault& fault, VmResult& result, Value*& R, const Value*& K, const Proto*& proto,
                     std::size_t& base, const Instr*& pc);
    // CP12C slice 2 default `for` opcodes (vm_iter.cpp).
    bool entry_snapshot(const Instr& in, Value& source, Fault& fault);
    bool op_iter_check(const Instr& in, Value* R, Fault& fault);
    bool op_array_elem(const Instr& in, Value* R, Fault& fault);
    bool op_array_elem_value(const Instr& in, Value* R, Fault& fault);
    bool op_object_keys(const Instr& in, Value* R, Fault& fault);
    bool op_object_lookup(const Instr& in, Value* R, Fault& fault);
    bool op_object_lookup_value(const Instr& in, Value* R, Fault& fault);
    bool op_iter_missing(const Instr& in, Fault& fault, const Proto* proto);
    bool op_iter(const Instr& in, Value* R, const Proto* proto, Fault& fault);
    bool native(const Instr& in, const Proto* proto, Value* R, std::string& output, Fault& fault);
    bool builtin(const Instr& in, const Proto* proto, Value* R, Fault& fault);  // CP14 built-ins
    bool struct_op(const Instr& in, const Note* note, Value* R, const Value* K, Fault& fault,
                   const Proto* proto);
    bool struct_method_op(const Instr& in, const Note* note, Value* R, const Value* K, Fault& fault,
                          const Proto* proto);  // vm_struct.cpp
    void flush_if_needed(std::string& output); void drain_parallel_output(std::string& output);
    static void native_emit(void* vm, std::string_view bytes); static void native_publish(void* vm);  // output order
    void finish_run(VmResult& result, std::string& output);
    bool in_loop_path(const Instr* pc) const;
    void note_large(const Instr* pc, Fault& fault);
    void collection_error_context(VmResult&, const Fault&, const Proto*, const Instr*) const;
    void error_result(VmResult& result, const Fault& fault, const Proto* proto, const Instr* pc) const;
    std::uint32_t report_offset(const Fault& fault, const Proto* proto, const Instr* pc) const;
    bool cancellation_requested() const;
    bool raise_catchable(Fault& fault, std::string code, std::string message, const Proto* proto, std::uint32_t offset);
    bool raise_cancelled(Fault& fault, const Proto* proto, std::uint32_t offset);
    std::shared_ptr<struct TaskState> current_task_state() const;  // R11: neutral identity/cancellation
    std::uint64_t current_task_identity();                        // task-scoped mutex ownership
    int coro_pre_native(const Instr& in, const Proto*& proto, Value*& R, const Value*& K, std::size_t& base,
                        const Instr*& pc, Fault& fault);          // cooperative mutex wait (-1: continue)
    bool memory_ok(Fault& fault) {
        const std::size_t live = live_heap_bytes();
        if (live > heap_peak_) heap_peak_ = live;
        return live <= heap_limit_ || memory_exceeded(fault);
    }
#if defined(__GNUC__)
    __attribute__((noinline, cold))
#endif
    bool memory_exceeded(Fault& fault);
    void update_heap_limit();
    // CP22 (vm_coro*.cpp). op_coro runs the coroutine opcodes and may switch
    // tasks (it reloads R/K/proto/base/pc): 0 = fault, 1 = dispatch, 2 = the run
    // ended. coro_uncaught completes a task's future with an uncaught stop (or
    // starts the drain after main's) and switches; coro_main_end does the same
    // for main's normal end; coro_teardown abandons what is left (exactly once).
    void coro_init();
    void session_begin_coroutines(const Proto* main); VmResult session_finish_coroutines(std::string& output);
    bool run_start(Value*& R, const Value*& K, const Proto*& proto, std::size_t& base, const Instr*& pc, Fault& fault,
                   VmResult& result);
    int op_coro(const Instr& in, Value*& R, const Value*& K, const Proto*& proto, std::size_t& base,
                const Instr*& pc, std::string& output, VmResult& result, Fault& fault);
    bool coro_uncaught(Fault& fault, VmResult& result, Value*& R, const Value*& K, const Proto*& proto,
                       std::size_t& base, const Instr*& pc);
    int coro_main_end(Value*& R, const Value*& K, const Proto*& proto, std::size_t& base, const Instr*& pc,
                      std::string& output, VmResult& result, Fault& fault);
    void coro_teardown(VmResult& result);
    void coro_abort_parallel() noexcept;
    int coro_call_value(const Instr& in, Value*& R, const Value*& K, const Proto*& proto, std::size_t& base,
                        const Instr*& pc, Fault& fault);
    std::unique_ptr<Coro, CoroDelete> coro_; std::vector<Value>* session_globals_ = nullptr;  // session globals
    std::shared_ptr<const TransferProtoMap> transfer_map_owner_;
    const TransferProtoMap* transfer_map_ = nullptr;
    VmResult run_loop(std::string& output);  // run()'s dispatch loop
    bool drain_collection_boundaries(const Fault&, std::size_t retained_depth,
                                      const Proto*, std::size_t base, const Instr* pc);
    std::vector<SortProtection> sort_protection_;  // B2 (owner E): vm_collection_sort.cpp
    std::uint32_t running_task() const noexcept;
    void protect_sort(const Value& receiver, std::size_t slot, std::size_t site);
    void release_sort(std::size_t slot) noexcept;
    void sweep_sort_protection() noexcept;
    void release_sort_protection() noexcept;
    bool program_has_collection_boundaries_ = false;
    const Program& program_;
    VmOptions options_;
    std::uint64_t shared_owner_token_ = 0;
    std::shared_ptr<handles::HandleTable> handle_table_owner_;
    handles::HandleTable& handle_table_;  // one Script context per run or persistent session
    handles::ContextId handle_context_ = 0;
    bool handle_context_open_ = false;
    std::vector<Value> stack_;
    std::vector<std::uint8_t> global_ready_;
    std::vector<Frame> frames_;
    std::vector<Handler> handlers_;
    std::vector<const Proto*> protos_;
    std::vector<Value> named_functions_;  // canonical named-function values (LoadFunction)
    const FunctionObject* closure_ = nullptr;  // the running closure
    CycleGraph cycle_graph_;
    std::uint64_t large_numbers_ = 0;
    std::uint64_t large_in_loop_path_ = 0;
    std::uint64_t lines_ = 0;  // newlines printed so far (evidence attribution)
    std::size_t heap_peak_ = 0;
    std::vector<std::uint64_t> large_lines_, derived_lines_;
    bool evidence_truncated_ = false;
    bool beyond_legacy_depth_ = false;
    Value return_value_;  // CP23: the last TopReturn value (see take_return_value)
    bool has_return_value_ = false;
    Value uncaught_error_;  // CP23: original uncaught Error (see take_uncaught_error)
    bool has_uncaught_error_ = false;
    std::string* coro_output_ = nullptr;  // CP23: output of the running coroutine unit
    std::size_t next_frame_check_ = kLegacyMaxDepth;  // Call takes its slow path at this depth
    std::size_t heap_limit_ = 0;  // heap_budget minus the stacks' bytes: the live-heap bound
    std::size_t global_taken_ = 0;  // C6: globals nulled by global_take and not yet put back
    std::uint64_t next_callable_display_id_ = 1;
    std::uint64_t next_session_callable_id_ = 1;
    std::unordered_map<std::string, StructRecipe> struct_recipes_;      // the current schema per name
    std::unordered_map<std::uint64_t, StructRecipe> struct_versions_;   // every version instances may still use
};
} // namespace nift::rt
