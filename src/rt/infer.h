#pragma once
// Static value-kind inference for the Runtime 2.0 compiler (CP12).
//
// The compilation unit is closed: every value of a compiled script comes from
// a literal, an operator, a top-level function or a parameter bound at one of
// the unit's own call sites (no input, no globals of other units). A
// flow-insensitive fixpoint over the whole unit therefore gives, for every
// expression node, a sound over-approximation of the kinds of values it can
// produce at run time (`kinds`), computed with structural types (the element
// type of arrays, the member types of objects by key; depth-capped).
//
// The compiler uses it to refuse, before execution, every operation whose
// legacy behaviour would depend on a run-time kind the VM does not reproduce
// exactly (D-015: refuse instead of modelling): type errors (`1 - "a"`,
// `"a" < 1`, `-"a"`, `s += 1`, `.size()` on a string, member access on a
// number, ...), legacy's prepared rendering of aggregates in concatenation,
// and location references to aggregates bound from places (aliasing). Only
// value-dependent errors with a fixed legacy diagnostic remain run-time
// errors (division by zero, index out of range, integer overflow, ...).
//
// Bindings are resolved with the compiler's lexical rules (block scopes for
// `if`/`while` bodies; a function's parameters and body share one scope).
// Parameters take the union of their arguments at every call site, returns
// the union of their return expressions (plus null when the end of the body
// is reachable). A function no call reaches has empty parameter kinds: its
// operations never execute and impose nothing.
#include "rt/ast.h"
#include "rt/globals.h"
#include "rt/resolver.h"

#include <cstddef>
#include <cstdint>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace nift::rt {
struct SessionCompileContext;
struct InvocationBinding;
namespace infer_detail { struct Ty; }

using KindSet = std::uint32_t;
inline constexpr KindSet kKindNull = 1u << 0;
inline constexpr KindSet kKindBool = 1u << 1;
inline constexpr KindSet kKindInt = 1u << 2;   // an integral number
inline constexpr KindSet kKindFrac = 1u << 3;  // a non-integral number
inline constexpr KindSet kKindString = 1u << 4;
inline constexpr KindSet kKindArray = 1u << 5;
inline constexpr KindSet kKindObject = 1u << 6;
inline constexpr KindSet kKindBytes = 1u << 7;     // equal to natives::kBytes (CP15)
#ifdef NIFT_KIND_MUTANT
// Test-only deliberate defect: two new kinds share one bit.
inline constexpr KindSet kKindFunction = kKindBytes;
#else
inline constexpr KindSet kKindFunction = 1u << 8;  // a first-class callable (CP12C)
#endif
inline constexpr KindSet kKindError = 1u << 9;     // reserved for CP13B
// CP17 W13: handles. Bit 11 is the handle family; bits 12-13 refine a handle
// whose resource kind is statically known (file/stream). Handle bits are
// deliberately outside kKindAll: no generic value operation admits a handle.
inline constexpr KindSet kKindHandle = 1u << 11;
inline constexpr KindSet kKindFile = kKindHandle | (1u << 12);
inline constexpr KindSet kKindStream = kKindHandle | (1u << 13);
inline constexpr KindSet kKindNumber = kKindInt | kKindFrac;
inline constexpr KindSet kKindAggregate = kKindArray | kKindObject;
inline constexpr KindSet kKindScalar = kKindNull | kKindBool | kKindNumber | kKindString;
inline constexpr KindSet kKindAll = kKindNull | kKindBool | kKindInt | kKindFrac | kKindString | kKindArray |
                                   kKindObject | kKindBytes | kKindFunction | kKindError;
// Derived from something the compiler refuses anyway (an unresolved name, an
// unsupported expression). Never permissive: every check treats it as "may be
// anything" and refuses (review CP12 round 1, D1); the unit is refused either
// way, at most for another reason.
inline constexpr KindSet kKindUnknown = 1u << 10;
// CP22: a future. Outside kKindAll (like CP17's handle bits 11-13): no generic
// value operation admits one; the coroutine flow check (compiler_coro.h)
// admits the positions whose legacy behaviour the VM reproduces.
inline constexpr KindSet kKindFuture = 1u << 14;
// CP22: a thread handle (legacy `thread(f, …)`): like a future, with join().
// The last bit of the 16-bit set (widening KindSet is compile-time only).
inline constexpr KindSet kKindThread = 1u << 15;
inline constexpr KindSet kKindTask = kKindFuture | kKindThread;  // either task handle
// CP23: shared concurrency objects (mutex, atomic<int>, atomic<bool>, channel).
// They live in the process-wide shared registry, outside isolate heaps; the
// bits are outside kKindAll, so generic value operations never admit them.
inline constexpr KindSet kKindMutex = 1u << 16;
inline constexpr KindSet kKindAtomicInt = 1u << 17;
inline constexpr KindSet kKindAtomicBool = 1u << 18;
inline constexpr KindSet kKindAtomic = kKindAtomicInt | kKindAtomicBool;
inline constexpr KindSet kKindChannel = 1u << 19;
inline constexpr KindSet kKindShared = kKindMutex | kKindAtomic | kKindChannel;
// Weekend collections (D-063): map(), set() and stack() values (rt::Kind::
// Collection). Outside kKindAll like the handle bits, so no generic value
// operation admits one by accident; top_ty (every kind at every depth)
// includes them, so a collection can never hide behind "anything".
inline constexpr KindSet kKindMap = 1u << 20;
inline constexpr KindSet kKindSet = 1u << 21;
inline constexpr KindSet kKindStack = 1u << 22;
inline constexpr KindSet kKindCollection = kKindMap | kKindSet | kKindStack;
// D-NEXT-refsem: a struct instance (an identity-bearing reference; formerly
// typed as an object). Outside kKindAll like the collection bits: no generic
// value operation admits one; the struct rules (compiler_structs.cpp) and the
// identity built-ins do. UnitKinds::struct_ids names the struct.
inline constexpr KindSet kKindStruct = 1u << 23;
// R2: first-class process values. Command is the mutable cmd() builder;
// Process is a started process handle. Both refine kKindHandle, so the R10
// handle-flow rules (calls, returns, captures, unwind) apply unchanged.
inline constexpr KindSet kKindCommand = kKindHandle | (1u << 24);
inline constexpr KindSet kKindProcess = kKindHandle | (1u << 25);
// Values legacy represents as tagged strings with identity (its collections
// and struct instances): the tag-observing refusals (D-063 section 3) apply.
inline constexpr KindSet kKindTagged = kKindCollection | kKindStruct;
// R7/R4: a value whose run-time kind is not statically known (an injected JSON
// value, or an element/member of one). It is not kKindUnknown (which means the
// compiler refuses the expression anyway): an operation on a kKindDynamic
// value is compiled to its ordinary runtime opcode/guard and validated against
// the reached value. The bit is outside kKindAll, so a precise value never
// acquires it by accident.
inline constexpr KindSet kKindDynamic = 1u << 26;
inline constexpr KindSet kKindJsonValue = kKindScalar | kKindArray | kKindObject;
inline bool is_imprecise(KindSet kinds) { return (kinds & kKindDynamic) != 0; }
// A dynamic value with no non-JSON possibility beside it. Arithmetic results
// stay purely dynamic only for these; a dynamic union with a handle/collection
// keeps that possibility so later operations still validate the reached kind.
inline bool is_plain_dynamic(KindSet kinds) {
    return is_imprecise(kinds) && (kinds & ~(kKindJsonValue | kKindDynamic)) == 0;
}
static_assert(kKindBytes == (1u << 7));
#ifndef NIFT_KIND_MUTANT
static_assert(kKindFunction == (1u << 8));
#endif
static_assert(kKindError == (1u << 9));
static_assert(kKindUnknown == (1u << 10));
static_assert(kKindHandle == (1u << 11));
static_assert((kKindFile & kKindHandle) == kKindHandle && (kKindStream & kKindHandle) == kKindHandle);
static_assert((kKindFile & kKindStream) == kKindHandle);
static_assert((kKindAll & kKindUnknown) == 0 && (kKindAll & ~(kKindError | (kKindError - 1))) == 0);
static_assert((kKindAll & kKindHandle) == 0);
static_assert(kKindFuture == (1u << 14) && (kKindAll & kKindFuture) == 0 && kKindFuture != kKindUnknown);
static_assert(kKindThread == (1u << 15) && (kKindAll & kKindThread) == 0);
static_assert(kKindMutex == (1u << 16) && kKindAtomicInt == (1u << 17) &&
              kKindAtomicBool == (1u << 18) && kKindChannel == (1u << 19));
static_assert((kKindAll & kKindShared) == 0 && (kKindUnknown & kKindShared) == 0);
static_assert((kKindAll & kKindStruct) == 0 && (kKindStruct & (kKindCollection | kKindShared | kKindTask)) == 0);
static_assert((kKindCommand & kKindHandle) == kKindHandle && (kKindProcess & kKindHandle) == kKindHandle);
static_assert((kKindCommand & kKindProcess) == kKindHandle);
static_assert((kKindAll & kKindCollection) == 0 && (kKindShared & kKindCollection) == 0 &&
              (kKindCollection & (kKindHandle | kKindFile | kKindStream | kKindTask | kKindUnknown)) == 0);
static_assert(kKindDynamic == (1u << 26) && (kKindAll & kKindDynamic) == 0 && kKindDynamic != kKindUnknown);

struct SessionInferenceProof {
    std::unordered_set<std::uint64_t> historical_calls;
    std::unordered_map<std::uint64_t, std::size_t> historical_owners;
    std::unordered_map<std::size_t, std::unordered_set<std::size_t>> call_edges;
    std::unordered_set<std::uint64_t> unproved_current_calls;
};
struct UnitKinds {
    std::shared_ptr<SessionInferenceProof> session_proof;  // absent from ordinary analysis
    bool historical_call(std::uint64_t site) const {
        return session_proof && session_proof->historical_calls.count(site);
    }
    std::unordered_map<NodeId, std::shared_ptr<const infer_detail::Ty>> session_decl_shapes;
    std::unordered_map<std::string, std::shared_ptr<const infer_detail::Ty>> binding_shapes;
    // B5 (U6): the session heap's contents after this unit (Inference::heap_site_), joined into
    // SessionCompileContext::heap when the unit is published.
    std::shared_ptr<const infer_detail::Ty> session_heap, session_heap_objects;
    // B5 (U6): the bindings this unit proved private, with their structure (SessionSymbol::heap_contents).
    std::unordered_map<std::string, std::shared_ptr<const infer_detail::Ty>> session_private;
    std::unordered_map<NodeId, std::shared_ptr<const infer_detail::Ty>> session_shapes;
    std::vector<KindSet> kinds;  // per NodeId (expressions)
    // CP12C slice 2: for an iterable expression node, the kinds of the values
    // the default `for` binds (array elements, or object values for the pair
    // form). The compiler does not otherwise keep structural element types.
    std::unordered_map<NodeId, KindSet> elements;
    // False when the fixpoint ran out of its walk budget: the kinds are then
    // not sound and the compiler refuses the unit (`analysis-limit:kinds`),
    // never compiles it with weakened checks (review CP12 round 1, D1).
    std::unordered_map<NodeId, std::vector<NodeId>> callable_targets;
    std::unordered_map<NodeId, bool> callable_unknown;
    std::unordered_set<NodeId> collection_lambdas;
    std::unordered_map<NodeId,NodeId> bindings;
    std::unordered_map<NodeId,KindSet> collection_elements;
    // D-063 (units that construct a collection, UnitPlan::collections).
    // Legacy's collections are tag strings, which its scalar rules accept:
    // collection_elements_of: expressions that may have a map, set or stack
    // as a direct element or member (`[m].contains(x)`, `max(a)` with
    // a := [m, m]; deeper nesting fails the same way in both engines);
    // collection_holders: expressions that may hold one at any depth
    // (legacy's shared-state transfer check and the shown result of an eval
    // or session statement look at every depth); collection_inspections: the
    // member nodes of array method calls that would compare or key on a
    // collection (a plain sort's elements, a key or comparator callback's
    // result). The compiler refuses those uses only.
    std::unordered_set<NodeId> collection_elements_of;
    std::unordered_set<NodeId> collection_holders;
    std::unordered_set<NodeId> collection_inspections;
    std::unordered_set<NodeId> collection_text_numbers;
    // D-NEXT-refsem: for an expression that may be a struct instance, the
    // struct (an index of UnitPlan::structs; -2: several structs or other
    // values too). The compiler admits field access and method calls on a
    // bare-name receiver whose kinds are exactly kKindStruct and whose struct
    // is known here.
    std::unordered_map<NodeId, int> struct_ids;
    // CP22: expressions whose value is, or may contain at any depth, a future.
    std::unordered_set<NodeId> future_holders;
    bool converged = false;
    std::size_t walks = 0;  // unit walks the worklist needed (statistics, tests)
    // B4b 23: the analysis work as deterministic counts (the compile-scaling gate,
    // docs/runtime-2/checkpoints/b4b-element-types.md section 15). `nodes` and `enqueues`
    // exist in B4a's analysis too (its baseline is measured with the same counters).
    struct Work {
        std::size_t nodes = 0;             // expressions and statements visited by the walks
        std::size_t enqueues = 0;          // units queued for a walk
        // B4b 28 (review of 4c9632b8, M-1): every reader check, i.e. every call of enqueue, whether
        // it queues the unit or finds it queued already (`enqueues` counts only the former, so a
        // dependent list re-scanned at every growth looked linear)
        std::size_t reader_checks = 0;
        std::size_t materializations = 0;  // site reads computed (not taken from the memo)
        std::size_t site_unions = 0;       // site classes merged
        std::size_t reader_moves = 0;      // reader entries moved by those merges
        std::size_t site_items = 0;        // site entries of values mapped to their classes (a type's size)
        std::size_t unite_items = 0;       // types built by unions of types, with their operands' entries
    } work;
    KindSet of(NodeId id) const {
        return id < kinds.size() ? kinds[id] : static_cast<KindSet>(kKindAll | kKindUnknown);
    }
};

// `max_walks` bounds the worklist (0: 64 walks per unit + 1024); beyond it
// the result is not converged.
// `globals` (CP12b, rt/globals.h): a function's free name that resolves to a
// top-level binding reads that binding's kinds, and its writes widen them for
// every unit (one shared slot); nullptr: free names are unknown, as before.
// `invocation`: a script unit's `cmd`/`args` (CompileLimits::invocation),
// seeded exactly as a session's namespace symbols; ignored with `session`.
UnitKinds infer_unit_kinds(const Ast& ast, NodeId root, const UnitPlan& plan, std::size_t max_walks = 0,
                           const GlobalPlan* globals = nullptr, const SessionCompileContext* session = nullptr,
                           const std::vector<InvocationBinding>* invocation = nullptr);

} // namespace nift::rt
