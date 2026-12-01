#include "rt/session.h"
#include "rt/heap.h"
#include "rt/string.h"
#include "rt_test.h"
#include <iostream>
using namespace nift::rt;
int main(int argc, char** argv) {
    const std::string expect = argc > 1 ? argv[1] : "control";
    VmSession session;
    std::string output;
    auto r = session.execute("x:=5;fn(getx()){return x};f:=()=>x", "definitions", output);
    CHECK(r.admitted && r.execution.reason == StopReason::None);
    const auto f = session.value("f");
    if (expect == "owner") {
        CHECK(f.is(Kind::Function));
        if (f.is(Kind::Function)) CHECK(!f.heap_as<FunctionObject>()->program_owner);
        const auto status = rt_test::finish("CP19 session negative-control witness");
        if (!status) std::cout << "WITNESS owner\n";
        return status;
    }
    if (expect == "contract" || expect == "widened") {
        // B5 fix-up (review F7). The B4b-era witness (nested:=[[1]]; for(row:nested){row.push(()=>7)};
        // derived:=nested[0][1]; derived = ()=>9) no longer reaches the property: on B5 its third
        // statement is refused type:index (U6's single session-heap pool: nested[0] may be a number or a
        // callable), so neither binary got past it. It stays pinned below as a precision gap, so the
        // pin flags when it is fixed. The property M7 removes (session_shape_contract's root check: a
        // session binding's new root shape must lie within its recorded structure, re-checked after the
        // coherent recompile) is exercised directly:
        //   1. A binding recorded as a number rebound to a callable: refused before any effect, the
        //      binding unchanged (legacy: "cannot assign string to int binding"; 17f7964c refuses the
        //      same). The control refuses by the structural root contract (coherent re-check:
        //      session:binding-shape-contract); M7, without that check, falls to the coarser kind check
        //      (session:binding-contract). That reason is the discriminating observation.
        //   2. Coherent widening still admits a callable rebound to another callable (both binaries);
        //      the retained alias keeps the earlier callable.
        // Differential search (b5-refsem.md 11.3): 2,091 generated sessions on B5 production and an M7
        // CLI show no admission or output difference, only this refusal reason (32 sessions): under
        // U6 the contents a stale recorded structure would describe are re-seeded from the session
        // heap or the binding's private class, so the coherent recompile M7 skips is no longer needed
        // for contents.
        r = session.execute("held:=[1];derived:=held[0];oldderived:=derived", "number-binding", output);
        CHECK(r.admitted && r.execution.reason == StopReason::None);
        r = session.execute("derived = ()=>9;print(\"ONCE\")", "kind-changing-rebind", output);
        CHECK(!r.admitted && r.vm_executions == 0 && r.legacy_executions == 0 && output.empty());
        CHECK(r.refusal == (expect == "contract" ? "session:binding-contract" : "session:binding-shape-contract"));
        output.clear();
        r = session.evaluate("derived", "binding-unchanged", output);
        CHECK(r.admitted && r.execution.reason == StopReason::None && r.value.as_int() == 1);
        r = session.execute("cb:=()=>7;oldcb:=cb", "callable-binding", output);
        CHECK(r.admitted && r.execution.reason == StopReason::None);
        const auto original = session.value("cb");
        output.clear();
        r = session.execute("cb = ()=>9;print(\"ONCE\")", "use-widened-bound", output);
        CHECK(r.admitted && r.execution.reason == StopReason::None && r.vm_executions == 1);
        CHECK(output == "ONCE\n" && session.value("cb").heap() != original.heap());
        output.clear();
        r = session.evaluate("cb()", "future-call", output);
        CHECK(r.admitted && r.execution.reason == StopReason::None && r.value.as_int() == 9);
        r = session.evaluate("oldcb()", "retained-alias", output);
        CHECK(r.admitted && r.execution.reason == StopReason::None && r.value.as_int() == 7);
        // The former `type:index` precision witness now runs (legacy-equal).
        r = session.execute("nested:=[[1]]", "nested-state", output);
        CHECK(r.admitted && r.execution.reason == StopReason::None);
        r = session.execute("for(row:nested){row.push(()=>7)}", "nested-effect", output);
        CHECK(r.admitted && r.execution.reason == StopReason::None && r.vm_executions == 1);
        r = session.execute("derived2:=nested[0][1]", "nested-reader", output);
        CHECK(r.admitted && r.execution.reason == StopReason::None && r.vm_executions == 1);
        output.clear();
        r = session.evaluate("derived2()", "nested-reader-call", output);
        CHECK(r.admitted && r.execution.reason == StopReason::None && r.value.as_int() == 7);
        const auto status = rt_test::finish("CP19 coherent widening negative-control witness");
        if (!status) std::cout << "WITNESS " << expect << '\n';
        return status;
    }
    const auto count = session.binding_count();
    const auto expected_x = expect == "state" ? 0 : 5;
    CHECK(session.value("x").as_int() == expected_x);
    output.clear();
    r = session.evaluate("getx()", "read", output);
    CHECK(r.admitted && r.execution.reason == StopReason::None && r.value.as_int() == expected_x);
    r = session.execute("leaked:=77;print(\"FORBIDDEN\");\"A\".encode(\"utf-8\")", "refusal", output);
    CHECK(!r.admitted && !r.refusal.empty() && r.vm_executions == 0 && r.legacy_executions == 0);
    CHECK(output.empty() && session.value("x").as_int() == expected_x);
    CHECK(session.value("f").heap() == f.heap());
    CHECK(session.contains("leaked") == (expect == "publish"));
    CHECK(session.binding_count() == count + (expect == "publish" ? 1 : 0));
    output.clear();
    r = session.execute("x+=1;print(\"ONCE\");throw error(\"stop\")", "runtime", output);
    CHECK(r.admitted && r.execution.reason == StopReason::Error && r.vm_executions == 1);
    CHECK(output == "ONCE\n");
    CHECK(session.value("x").as_int() == expected_x + (expect == "runtime" ? 0 : 1));
    output.clear();
    r = session.execute("saved:=error(\"seed\");o:={\"fail\":()=>{throw error(\"cross\")}}", "original-source", output);
    CHECK(r.admitted && r.execution.reason == StopReason::None);
    r = session.execute("try{o.fail()}catch(e){saved=e}", "catcher", output);
    CHECK(r.admitted && r.execution.reason == StopReason::None);
    auto error = session.value("saved");
    CHECK(error.is(Kind::Error));
    if (error.is(Kind::Error)) {
        CHECK(error.heap_as<ErrorObject>()->source == (expect == "source" ? "catcher" : "original-source"));
        CHECK(error.heap_as<ErrorObject>()->message == "cross");
    }
    r = session.execute("a:=[0,0];tick:=0", "assignment-state", output);
    CHECK(r.admitted && r.execution.reason == StopReason::None);
    r = session.evaluate("(a[1]=(tick+=1))", "assignment-value", output);
    CHECK(r.admitted && r.execution.reason == StopReason::None);
    const int assigned = expect == "assignment" ? 2 : 1;
    CHECK(r.value.as_int() == assigned && session.value("tick").as_int() == assigned);
    std::weak_ptr<const Program> owner;
    CHECK(f.is(Kind::Function));
    if (f.is(Kind::Function)) owner = f.heap_as<FunctionObject>()->program_owner;
    CHECK(owner.expired() == (expect == "owner"));
    session.close();
    CHECK(owner.expired() == (expect == "owner"));
    const auto status = rt_test::finish("CP19 session negative-control witness");
    if (!status) std::cout << "WITNESS " << expect << '\n';
    return status;
}
