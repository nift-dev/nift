#include "rt/vm_report.h"
#include "rt/parallel_task.h"

#include "rt/aggregate.h"
#include "rt/aggregate_collection.h"
#include "rt/vm_in_place.h"
#include "rt/compare.h"
#include "rt/copy_graph.h"
#include "rt/error.h"
#include "rt/heap.h"
#include "rt/cell.h"
#include "rt/text_type.h"
#include "rt/vm_mutants.h"
#include "rt/native.h"
#include "rt/shared_state.h"
#include "rt/render.h"
#include "rt/template_output.h"
#include "rt/string.h"
#include "rt/vm_ops.h"
#include "rt/vm_element_path.h"

namespace nift::rt {

bool length_of(const Note* note, const Value& value, LengthMode mode, bool loop, Value& out, Fault& fault) {
    if (mode == LengthMode::StreamLine && value.is(Kind::Null))
        return raise(fault, StopReason::Error,
                     "unknown value or malformed expression: " + (note ? note->text : std::string()));
    const bool size = mode == LengthMode::Size;
    if (value.is(Kind::Bytes)) {
        out = Value::integer(static_cast<std::int64_t>(bytes_of(value).size()));
        return true;
    }
    if (value.is(Kind::Array)) {
        out = Value::integer(static_cast<std::int64_t>(array_size(value)));
        return true;
    }
    if (value.is(Kind::Collection)) {
        if (size) {
            out = Value::integer(static_cast<std::int64_t>(collection_size(value)));
            return true;
        }
        // Legacy's prepared loop evaluator reads length() of a collection as
        // the length of its internal tag string; the serial is tracked with
        // the VM's collection creation order (D-018).
        if (loop) { out = Value::integer(collection_tag_length(value)); return true; }
    }
    if (value.is(Kind::Object)) {
        // size() counts members; length() rejects an object, except in legacy's
        // prepared loop code, where length() counts members too.
        if (!size && !loop)
            return raise(fault, StopReason::Error,
                         "unknown value or malformed expression: " + (note ? note->text : std::string()));
        out = Value::integer(static_cast<std::int64_t>(object_size(value)));
        return true;
    }
    if (value.is(Kind::String)) {
        if (size)
            return raise(fault, StopReason::Error, "size: unsupported for this value");
        std::int64_t count = 0;
        for (char c : string_view_of(value))
            if ((static_cast<unsigned char>(c) & 0xc0u) != 0x80u) ++count;
        out = Value::integer(count);
        return true;
    }
    if (value.is_number())
        return raise(fault, StopReason::Error,
                     std::string(size ? "size" : "length") + ": unsupported for this value");
    return raise(fault, StopReason::Error,
                 "unknown value or malformed expression: " + (note ? note->text : std::string()));
}

namespace {
inline const Note* note_at(const Proto* proto, const Instr* pc) {
    return proto->note(static_cast<std::size_t>(pc - proto->code.data()));
}
inline bool truth(const Value& v) { return v.is(Kind::Bool) ? v.as_bool() : truthy(v); }
} // namespace
#define RK(x) (((x) & kConstantBit) ? K[(x) & 0x7fffu] : R[(x)])

// Evidence only: is `pc` running in code legacy runs on its prepared (loop)
// evaluator? Its own flag, or a call made from such code below it.
bool Vm::in_loop_path(const Instr* pc) const {
    if (pc->flags & kInstrLoopPath) return true;
    for (const Frame& frame : frames_)
        if ((frame.ret - 1)->flags & kInstrLoopPath) return true;
    return false;
}

void Vm::note_large(const Instr* pc, Fault& fault) {
    const bool operand = fault.large_operand;
    fault.large = fault.large_operand = false;
    ++large_numbers_;
    if (!in_loop_path(pc)) return;
    ++large_in_loop_path_;
    // Per-line attribution (review CP12 round 1, D4): the output line this
    // operation can affect is the next one printed (index lines_).
    const auto record = [this](std::vector<std::uint64_t>& lines) {
        if (!lines.empty() && lines.back() == lines_) return;
        if (lines.size() >= kMaxEvidenceLines) { evidence_truncated_ = true; return; }
        lines.push_back(lines_);
    };
    record(large_lines_);
    if (operand) record(derived_lines_);
}

std::uint32_t Vm::report_offset(const Fault& fault, const Proto* proto, const Instr* pc) const {
    std::uint32_t offset = proto->offsets[static_cast<std::size_t>(pc - proto->code.data())];
    if ((pc->op == OpCode::CellLoad || pc->op == OpCode::CellLoadAlias || pc->op == OpCode::GetUpvalue) &&
        fault.message.rfind("reference target no longer exists: ", 0) == 0)
        offset = selector_offset(offset);
    if (fault.use_call_site) offset = main_offset(offset);
    if (fault.reason == StopReason::Error && pc->op == OpCode::GetIndex && !frames_.empty()) {
        const Frame& caller = frames_.back();
        const Instr* call = caller.ret - 1;
        const Note* note = note_at(caller.proto, call);
        if (note && note->indexed_capture_call)
            offset = caller.proto->offsets[static_cast<std::size_t>(call - caller.proto->code.data())];
    }
    MUTATE_ERROR_OFFSET(offset)
    return offset;
}

void Vm::error_result(VmResult& result, const Fault& fault, const Proto* proto, const Instr* pc) const {
    fault_into(result, fault);
    constexpr char kRecursion[] = "callable recursion depth exceeded";
    const bool recursion = result.message.rfind(kRecursion, 0) == 0;
    const bool uncaught_error = fault.reason == StopReason::Error && fault.catchable && fault.error.is(Kind::Error);
    if (uncaught_error) result.message = fault.error.heap_as<ErrorObject>()->message;
    if (fault.reason == StopReason::Error && !recursion) {
        bool in_expression_lambda = closure_ != nullptr && closure_->is_lambda && closure_->expression_body;
        for (const Frame& frame : frames_)
            in_expression_lambda =
                in_expression_lambda ||
                (frame.closure != nullptr && frame.closure->is_lambda && frame.closure->expression_body);
        if (in_expression_lambda) result.message = "lambda body error: " + result.message;
        // A vanished selector read in a lambda return belongs to that return
        // statement. Other expression errors retain the existing D-018 policy.
        bool return_call = (pc->flags & kInstrReturnCall) &&
                           (pc->op == OpCode::CellLoad || pc->op == OpCode::GetUpvalue) &&
                           fault.message.rfind("reference target no longer exists: ", 0) == 0;
        bool in_lambda = closure_ != nullptr && closure_->is_lambda;
        std::size_t error_returns = 0;
        for (const Frame& frame : frames_) {
            return_call = return_call || frame.return_call;
            in_lambda = in_lambda || (frame.closure != nullptr && frame.closure->is_lambda);
            if (frame.return_call) ++error_returns;
        }
        const Note* raised = note_at(proto, pc);
#if defined(NIFT_DEADCODE_MUTANT) && NIFT_DEADCODE_MUTANT == 6  // test-only: callers' return: prefixes dropped
        raised = nullptr;
#endif
        if (uncaught_error || (raised != nullptr && raised->deferred_raise)) {  // slot 3: deferred raise
            for (std::size_t k = 0; k < error_returns; ++k) result.message = "return: " + result.message;
        } else if (return_call && in_lambda && result.message.rfind("return: ", 0) != 0) {
            result.message = "return: " + result.message;
        }
    }
    if (pc->op == OpCode::SessionNumeric && fault.reason == StopReason::Error && !fault.catchable) {
        bool collection = false;
        for (const auto& frame : frames_) collection = collection || (frame.ret - 1)->op == OpCode::CollectionCall;
#if !defined(NIFT_SESSION_ADMISSION_MUTANT) || NIFT_SESSION_ADMISSION_MUTANT != 21
        if (!collection) {
            result.message = fault.message;
            const auto expression = [](const FunctionObject* closure) {
                return closure && closure->is_lambda && closure->expression_body;
            };
            if (expression(closure_)) result.message = "lambda body error: " + result.message;
            if (pc->flags & kInstrReturnCall) result.message = "return: " + result.message;
            for (auto frame = frames_.rbegin(); frame != frames_.rend(); ++frame) {
                const auto* note = note_at(frame->proto, frame->ret - 1);
                if (frame->return_call || (note && note->session_numeric_return))
                    result.message = "return: " + result.message;
                if (expression(frame->closure) && result.message.rfind("return: ", 0) != 0)
                    result.message = "lambda body error: " + result.message;
            }
        }
#endif
    }
    if (fault.reason == StopReason::Error && !fault.catchable &&
        fault.message.rfind("cannot change binding type:", 0) == 0) {
        // Legacy's prepared (loop) binding-type check carries one "return: "
        // per caller frame whose call is a return value outside a loop region.
        result.message = fault.message;
        for (const auto& frame : frames_)
            if (frame.return_call && !((frame.ret - 1)->flags & kInstrLoopPath))
                result.message = "return: " + result.message;
    }
    if (fault.reason == StopReason::Error && !fault.catchable &&
        (pc->flags & kInstrReturnError) &&
        (pc->op == OpCode::GetMember || pc->op == OpCode::Length)) {
        result.message = "return: " + fault.message;  // the read's own return statement
        for (const auto& frame : frames_)  // return-valued callers outside a loop region
            if (frame.return_call && !((frame.ret - 1)->flags & kInstrLoopPath))
                result.message = "return: " + result.message;
    }
    if (pc->op == OpCode::OrderGuard && fault.reason == StopReason::Error && !fault.catchable) {
        // D-018: the VM's message must not depend on the caller's context.
        result.message = fault.message;
    }
    if (uncaught_error) {
        const auto* error = fault.error.heap_as<ErrorObject>();
        result.error_origin = !error->source.empty() && error->line != 0 && error->column != 0;
        result.origin_source = result.error_origin ? error->source : std::string();
        result.origin_line = result.error_origin ? static_cast<std::uint32_t>(error->line) : 0;
        result.origin_column = result.error_origin ? static_cast<std::uint32_t>(error->column) : 0;
    }
    result.offset = report_offset(fault, proto, pc);
    collection_error_context(result, fault, proto, pc);
    if (result.report_origin.path.empty()) {
        const auto* owner = fault.use_call_site && !frames_.empty() ? frames_.front().proto : proto;
        if (owner->session_source) result.report_origin = owner->session_source->at(result.offset);
    }
    result.main_offset = main_offset(result.offset);  // CP12b (vm_frames.cpp)
    result.error_in_loop_path = in_loop_path(pc);
}

bool Vm::native(const Instr& in, const Proto* proto, Value* R, std::string& output, Fault& fault) {
    for (std::uint16_t k = 0; k < (in.c & kCallWindowMask); ++k)  // B4: c's top bit is the dispatch flag
        if (is_cell(R[in.a + k])) return internal(fault, "cell reached a native");
    switch (static_cast<NativeId>(in.b)) {
        case NativeId::TemplateBinding: case NativeId::TemplateInsert: case NativeId::TemplateBindingValue: {
            const auto* values = options_.template_values;
            if (!values || !R[in.a].is(Kind::Int) || R[in.a].as_int() < 0 ||
                static_cast<std::uint64_t>(R[in.a].as_int()) >= values->size())
                return internal(fault, "missing template invocation slot");
            const auto slot = static_cast<std::size_t>(R[in.a].as_int());
            if (static_cast<NativeId>(in.b) == NativeId::TemplateInsert && options_.template_insert) {
                std::string resolved;
                const char* error = options_.template_insert(
                    options_.template_insert_context, static_cast<std::uint16_t>(slot), &resolved);
                if (error) return raise(fault, StopReason::Internal, error);
                template_insert(output, resolved);
                R[in.a] = Value();
                return true;
            }
            const auto& text = (*values)[slot];
            if (static_cast<NativeId>(in.b) == NativeId::TemplateBindingValue) R[in.a] = make_string(std::string_view(text));
            else {
                if (static_cast<NativeId>(in.b) == NativeId::TemplateInsert) template_insert(output, text);
                else output += text;
                R[in.a] = Value();
            }
            return true;
        }
        case NativeId::TemplateAppend: {
            if (!append_rendered(R[in.a], output))
                return raise(fault, StopReason::Internal, "unadmitted template output type");
            R[in.a] = Value();
            return true;
        }
        case NativeId::TemplateBlockBegin: {
            if (!options_.template_output) return internal(fault, "missing template output state");
            options_.template_output->blocks.push_back({output.size(), template_indent_of(output)});
            R[in.a] = Value();
            return true;
        }
        case NativeId::TemplateBlockEnd: {
            if (!options_.template_output || options_.template_output->blocks.empty())
                return internal(fault, "missing template output state");
            auto frame = std::move(options_.template_output->blocks.back());
            options_.template_output->blocks.pop_back();
            if (frame.offset > output.size()) return internal(fault, "template output offset");
            std::string segment = output.substr(frame.offset);
            output.resize(frame.offset);
            template_append_block(output, segment, frame.indent);
            R[in.a] = Value();
            return true;
        }
        case NativeId::TemplateLoopInit: {
            if (!options_.template_output) return internal(fault, "missing template output state");
            options_.template_output->loops.push_back({template_indent_of(output), true});
            R[in.a] = Value();
            return true;
        }
        case NativeId::TemplateLoopIter: {
            if (!options_.template_output || options_.template_output->loops.empty())
                return internal(fault, "missing template output state");
            auto& loop = options_.template_output->loops.back();
            if (!loop.first) { output.push_back('\n'); output += loop.indent; }
            loop.first = false;
            R[in.a] = Value();
            return true;
        }
        case NativeId::TemplateLoopDone: {
            if (!options_.template_output || options_.template_output->loops.empty())
                return internal(fault, "missing template output state");
            options_.template_output->loops.pop_back();
            R[in.a] = Value();
            return true;
        }
        case NativeId::Print: {
            drain_parallel_output(output);
            const std::size_t before = output.size();
            Value printable = R[in.a];
            if (printable.is(Kind::Handle) && printable.handle_kind() == HandleKind::Atomic) {
                SharedOpError error;
                Value loaded;
                if (!shared_atomic_load(printable, loaded, error))
                    return raise_catchable(fault, error.code.empty() ? "runtime.invalid_argument" : error.code,
                                           error.message, proto, report_offset(fault, proto, &in));
                printable = std::move(loaded);
            }
            if (!native_print(printable, output, fault.message))
                return raise(fault, StopReason::Error, fault.message);
            for (std::size_t k = before; k < output.size(); ++k) lines_ += output[k] == '\n';
            R[in.a] = Value();
            flush_if_needed(output);
            return true;
        }
    }
    return builtin(in, proto, R, fault);  // CP14 built-ins; reports an unknown id
}

bool Vm::pack_variadic_args(const Proto& callee, std::uint16_t argc, Value* args, Fault& fault) {
    if (!callee.variadic) return true;
    const std::uint16_t first = callee.nparams - 1;
    if (argc < first) return internal(fault, "variadic argument window");
    const std::size_t count = argc - first;
    if (!mutation::reserve(heap_limit_, sizeof(ArrayObject) + count * sizeof(Value))) return memory_exceeded(fault);
    build::Array rest(count);
    for (std::uint16_t index = first; index < argc; ++index)
        rest.push(std::move(args[index]));
    args[first] = std::move(rest).publish();
    return memory_ok(fault);
}

bool Vm::cold(const Instr& in, const Proto* proto, const Note* note, Value* R, const Value* K,
              std::string& output, Fault& fault) {
    Value out;
    switch (in.op) {
        case OpCode::Nop: return true;
        case OpCode::CheckVariadicArity: {
            const Value& callable = R[in.a];
            if (!callable.is(Kind::Function)) return true;
            const auto* code = static_cast<const Proto*>(callable.heap_as<FunctionObject>()->code);
            if (code && code->variadic && !code->accepts_arity(in.b))
                return raise(fault, StopReason::Error, "lambda argument count mismatch");
            return true;
        }
        case OpCode::Div: if (!arith_slow(in, OpCode::Div, RK(in.b), RK(in.c), out, fault)) return false; break;
        case OpCode::Not: out = Value::boolean(!truth(R[in.b])); break;
        case OpCode::Truth: out = Value::boolean(truth(R[in.b])); break;
        case OpCode::Neg: if (!negate_slow(in, R[in.b], out, fault)) return false; break;
        case OpCode::Pos: if (!positive_slow(R[in.b], out, fault)) return false; break;
        case OpCode::CallNative: return native(in, proto, R, output, fault);
        case OpCode::NewArray:
        {
            build::Array array(in.c);
            for (std::uint16_t k = 0; k < in.c; ++k) {
                if (unsafe_aggregate_handle(R[in.b + k]))
                    return raise(fault, StopReason::Error,
                                 "host-handle-flow: cannot store a handle in an aggregate");
                array.push(R[in.b + k]);
            }
            out = std::move(array).publish();
            break;
        }
        case OpCode::NewObject: out = make_object(); break;
        case OpCode::MakeImmutable: mutation::make_immutable(R[in.a]); return true;
        case OpCode::LoadKFresh:  // B2 (b2-refrep.md 17, H1): a constant is a description; every
                                  // evaluation is a new graph, each nested aggregate fresh (clone_constant)
#if defined(NIFT_REFSEM_MUTANT) && NIFT_REFSEM_MUTANT == 31
            out = K[in.b];  // R-B7: the literal is the one shared pool constant again
#else
            if (clone_constant(K[in.b], out, heap_limit_) != CopyStatus::Ok)
                return raise(fault, StopReason::Internal, "memory budget exceeded");
#endif
            break;
        case OpCode::ObjectSet: {
            Value value = RK(in.c);
            if (!(note && note->internal_env) && unsafe_aggregate_handle(value))
                return raise(fault, StopReason::Error,
                             "host-handle-flow: cannot store a handle in an aggregate");
            // Tooling 2 (in place, tooling.md 2.4): the object NewObject made in this
            // register, filled key by key across instructions (no builder can live
            // in a register); the compiler keeps the register unaliased until done.
            const build::InPlaceKey key = VmInPlace::key();
            // rt-lint: storage-ok fresh, the value NewArray/NewObject just made
            Construction::object_set(key, R[in.a], Atom{in.b}, std::move(value));
            return true;
        }
        case OpCode::GetIndex:  // checkpoint 1: a failed step of an assignment path reports legacy's wording
            if (!get_index(note, R[in.b], RK(in.c), out, fault,
                           (in.flags & kInstrLoopPath) != 0 && !(note && note->textual_index)))
                return note && note->assign_path && path_step(note, R[in.b], RK(in.c), out, fault);
            break;
        case OpCode::SetIndex: {
            // Outside live injection the pointer is null; the helper's own
            // empty-vector early exit covers an injection VM with no captures.
            if (__builtin_expect(options_.caller_owned_containers != nullptr, 0) &&
                reject_unsafe_callable_store(R[in.a], RK(in.c), options_.unsafe_callable_codes,
                                             options_.caller_owned_containers, fault)) return false;
            bool cycle = false;
            if (set_index(note, R[in.a], RK(in.b), RK(in.c), fault, &cycle_graph_, &cycle)) return true;
            return cycle && mutation_failed(fault, proto, in, mutation::detail::cycle_failure(0), R[in.a].heap(),
                                            RK(in.c), "");
        }
        case OpCode::GetMember: if (!get_member(note, R[in.b], Atom{in.c}, out, fault)) return false; break;
        case OpCode::Push: {
            if (__builtin_expect(options_.caller_owned_containers != nullptr, 0) &&
                reject_unsafe_callable_store(R[in.a], RK(in.b), options_.unsafe_callable_codes,
                                             options_.caller_owned_containers, fault)) return false;
            bool cycle = false;
            if (push_value(R[in.a], RK(in.b), fault, note, &cycle_graph_, &cycle)) return true;
            return cycle && mutation_failed(fault, proto, in, mutation::detail::cycle_failure(0), R[in.a].heap(),
                                            RK(in.b), "");
        }
        case OpCode::Length:
            if (!length_of(note, R[in.b], static_cast<LengthMode>(in.c), (in.flags & kInstrLoopPath) != 0, out, fault))
                return false;
            break;
        case OpCode::TypeMeet:
            out = Value::integer(
                meet_text_types(static_cast<int>(RK(in.b).as_int()), static_cast<int>(RK(in.c).as_int())));
            break;
        default: return struct_op(in, note, R, K, fault, proto);  // CP12b structs (vm_struct.cpp)
    }
    R[in.a] = std::move(out);
    return true;
}

bool Vm::op_top_return(const Instr& in, Value* R, VmResult& result, Fault& fault, const Proto* proto) {
    if (is_cell(R[in.a]) && has_indexed_location(R[in.a]))
        return internal(fault, "indexed location escaped as a script value");
    if (const auto* note = note_at(proto, &in)) result.return_inspection = note->session_inspection;
    // CP23: the last TopReturn value, transferred out by isolate tasks. Only
    // an isolate (return_value_only) retains it: a persistent CP19 session VM
    // must not keep an extra reference to a command's value (and the
    // resources it may own) beyond that command.
    if (options_.return_value_only) {
        return_value_ = R[in.a];
        has_return_value_ = true;
    }
    // CP19: an eval/session command receives the value itself; an isolate task
    // (return_value_only) renders nothing; otherwise the rendered text.
    if (options_.return_value) *options_.return_value = R[in.a];
    else if (!options_.return_value_only && !append_rendered(R[in.a], result.return_text))
        return internal(fault, "script return value");
    result.returned = true;
    return pop_handlers_for_frame(0, fault);
}

void Vm::result_stats(VmResult& result) {
    result.beyond_legacy_depth = beyond_legacy_depth_;
    result.large_numbers = large_numbers_;
    result.large_in_loop_path = large_in_loop_path_;
    result.large_lines = std::move(large_lines_);
    result.derived_lines = std::move(derived_lines_);
    result.evidence_truncated = evidence_truncated_;
    result.output_lines = lines_;
    result.heap_peak = heap_peak_;
    result.heap_live = live_heap_bytes();
}

} // namespace nift::rt
