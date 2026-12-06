#pragma once
// Out-of-line operations of the Runtime 2.0 VM (CP11, CP12): the slow paths
// of the dispatch loop (mixed-kind arithmetic, string concatenation,
// comparisons, collection access, binding types) and the run-time errors the
// compiled subset can reach.
//
// CP12: nothing is replayed. Every operation either produces its result or
// stops the run with its error (message text here; the position is the
// instruction's source offset, chosen by the compiler). One meaning in every
// context (D-018): CP09 canonical arithmetic (checked int64 when both
// operands are integral, "signed 64-bit integer overflow", exact big numbers,
// doubles otherwise) and canonical messages, whether or not legacy would run
// the code on its prepared (loop) evaluator.
// Operand kinds the static inference proves impossible are reported as
// internal failures (they would be a compiler defect), never guessed.
#include "rt/atom.h"
#include "rt/opcodes.h"
#include "rt/proto.h"
#include "rt/value.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace nift::rt {
class CycleGraph;

struct Fault {
    StopReason reason = StopReason::None;
    Value error;  // Kind::Error payload iff reason == Error && catchable (C1)
    std::string message;
    // Set by an arithmetic slow path that met a number legacy calls large
    // (or a result out of range); the VM counts it and clears it (evidence
    // for the D-018 number policy, never a change of behaviour).
    bool large = false;
    // ... and one of its operands was large (the result may be a small number
    // or a boolean that still differs from legacy's double arithmetic).
    bool large_operand = false;
    // CP15 (codes from the CP13 taxonomy): the diagnostic code of an Error
    // stop when the raise has a specific one ("schema.rejected" for a
    // validate rejection, "limit.exceeded" for a resource limit), and whether
    // legacy raises it as a catchable Error. Empty: no specific code yet
    // (the VM diagnostic record, CP13 T2, assigns the rest).
    std::string code;
    bool catchable = false;
    bool use_call_site = false;  // diagnostic position belongs to the active call site
    // B2 (owner E, review M2): the protocol refused a mutation because the
    // receiver's comparator sort is running (Failure::SortProtected). Set only
    // where that outcome is raised (raise_refusal); Vm::handle_bail turns it
    // into the catchable runtime.sort_receiver_mutated. Never inferred from text.
    bool sort_protected = false;
};

inline constexpr std::int64_t kSafeInteger = std::int64_t(1) << 53;
inline bool safe_integer(std::int64_t v) { return v > -kSafeInteger && v < kSafeInteger; }

// Mutation gate (review CP12 round 2, `make test-rt-vm-mutants`): a build
// with -DNIFT_VM_MUTANTS selects one deliberate VM bug with NIFT_VM_MUTANT=n
// (1..8); the differential gates must reject each. Normal builds contain no
// mutant code: every use is inside #ifdef NIFT_VM_MUTANTS.
#ifdef NIFT_VM_MUTANTS
int vm_mutant();
#endif

bool raise(Fault& fault, StopReason reason, std::string message);
// R4 containment: a live injection's child Program owns the Proto of every
// callable it creates. Such a callable may not be stored into any cell or
// aggregate during the child run (conservative child-local refusal included).
bool contains_unsafe_callable(const Value& value, const std::vector<const void*>* child_codes, int depth = 0);
bool reject_unsafe_callable(const Value& value, const std::vector<const void*>* child_codes, Fault& fault);
bool reject_unsafe_callable_store(const Value& receiver, const Value& stored,
                                  const std::vector<const void*>* child_codes,
                                  std::vector<const void*>* caller_owned, Fault& fault);
void collect_live_owned_containers(const Value& value, std::vector<const void*>& out);
void adopt_live_owned_containers(const Value& value, std::vector<const void*>* caller_owned);
bool retain_escaped_callables(const Value& value, const std::vector<const void*>* child_codes,
                              const std::shared_ptr<const Program>& owner);
bool internal(Fault& fault, const char* what);
namespace mutation {
struct Outcome;
}
// An ordinary refusal of the mutation protocol (not a cycle or a budget stop):
// the Error with its text, marking a sort-protection refusal (Fault::sort_protected).
bool raise_refusal(Fault& fault, const mutation::Outcome& out);

// Legacy's large_num: an exact big number or |n| >= 2^53.
bool is_large(const Value& value);

// Add, Sub, Mul, Div, Mod (`op`); string concatenation for Add. `out` may
// alias an operand.
bool session_numeric(const Value& left, const Value& right, Fault& fault);
// OrderGuard: two numbers or two strings pass; anything else raises the noted legacy fatal Error.
bool order_guard(const Value& left, const Value& right, const struct Note* note, Fault& fault);
bool arith_slow(const Instr& in, OpCode op, const Value& left, const Value& right, Value& out, Fault& fault);
// `x += y`: numbers, or two strings (appended in place when unshared).
bool add_assign_slow(const Instr& in, Value& target, const Value& right, Fault& fault);
// Lt, Le, Gt, Ge, Eq, Ne.
bool compare_slow(OpCode op, const Value& left, const Value& right, bool& result, Fault& fault);
bool negate_slow(const Instr& in, const Value& value, Value& out, Fault& fault);
bool positive_slow(const Value& value, Value& out, Fault& fault);

// Legacy binding types (nift_binding_type): null 0, bool 1, int 2 (an
// integral number), double 3, string 4, array 5, object (json) 6, ...
std::int64_t binding_tag(const Value& value);
const char* binding_type_name(std::int64_t tag);
inline std::int64_t fast_tag(const Value& value) { return value.is(Kind::Int) ? 2 : binding_tag(value); }
inline bool tag_assignable(std::int64_t from, std::int64_t to) { return from == to || (from == 2 && to == 3); }
// Legacy nift_binding_type_from_text: a text type of 3 wins, 2 or none defer
// to the value, another known type (a referenced binding's) wins.
inline std::int64_t text_binding_type(std::int64_t text_type, const Value& value) {
    if (text_type == 3) return 3;
    if (text_type >= 0 && text_type != 2) return text_type;
    return fast_tag(value);
}
// The error of a failed binding-type check (`assigned` is the type legacy
// computed for the value; `name` the binding).
bool binding_type_error(std::int64_t assigned, std::int64_t binding, const Note* note, Fault& fault,
                        bool loop = false);

bool get_index(const Note* note, const Value& object, const Value& key, Value& out, Fault& fault,
               bool prepared = false);
// set_index and push_value: the SetIndex and Push implementations (the
// mutation protocol). `graph`: the VM's cycle graph (null: the default); a
// refused cycle sets *cycle and returns false without raising (the VM raises
// the catchable runtime.reference_cycle), or, with no `cycle`, raises an
// ordinary error.
bool set_index(const Note* note, Value& object, const Value& key, const Value& value, Fault& fault,
               const CycleGraph* graph = nullptr, bool* cycle = nullptr);
bool get_member(const Note* note, const Value& object, Atom key, Value& out, Fault& fault);
bool push_value(Value& array, const Value& value, Fault& fault, const Note* note = nullptr,
                const CycleGraph* graph = nullptr, bool* cycle = nullptr);
enum class LengthMode : std::uint16_t { Length, Size, StreamLine };
bool length_of(const Note* note, const Value& value, LengthMode mode, bool loop, Value& out, Fault& fault);

} // namespace nift::rt
