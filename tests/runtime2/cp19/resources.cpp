#include "rt/session.h"
#include "rt/handles/file_resource.h"
#include "rt/handles/handle_box.h"
#include "rt/string.h"
#include "rt/host/process_handles.h"
#include "rt/host/process.h"
#include "rt_test.h"
#include <filesystem>
#include <fstream>
#include <iostream>
#include <type_traits>
static_assert(!std::is_copy_constructible_v<nift::rt::Vm>);
static_assert(!std::is_move_constructible_v<nift::rt::Vm>);
using namespace nift::rt;
namespace {
SessionResult run(VmSession& session, const std::string& source, StopReason expected=StopReason::None) {
    std::string output; auto result=session.execute(source,"resource-command",output);
    if (!result.admitted || result.execution.reason!=expected)
        std::cerr<<"SOURCE "<<source<<" REFUSAL "<<result.refusal<<" ERROR "<<result.execution.message<<'\n';
    CHECK(result.admitted); CHECK(result.vm_executions==1); CHECK(result.legacy_executions==0);
    CHECK(result.execution.reason==expected); return result;
}
std::string quoted(const std::filesystem::path& path) { return '"'+path.generic_string()+'"'; }
}
int main(int argc,char** argv) {
    if(argc!=2)return 2;
    const std::filesystem::path root=argv[1];std::filesystem::create_directories(root);
    const auto p=root/"p";{std::ofstream file(p);file<<"original\n";}
    {
        VmSession session;
        run(session,"f:=file("+quoted(p)+");f.open(\"rw\")");
        Value first=session.value("f"); CHECK(first.boxed_handle());
        run(session,"if(true){f:=file("+quoted(p)+");f.open(\"r\");f.close()}");
        CHECK(session.value("f").heap()==first.heap());
        run(session,"a:=[1]");run(session,"a.push(\"wide\")");
        run(session,"g:=f"); CHECK(session.value("g").heap()==first.heap());
        first=Value();
        run(session,"f = file("+quoted(root/"new")+")");
        run(session,"g.write(\"changed\")"); run(session,"g.revert()");
        run(session,"g.close()");
        // D-039 amendment: closing a file() closes only its buffer.
        auto repeated=run(session,"g.close()",StopReason::Error);
        CHECK(repeated.execution.message=="close: file is not open"); CHECK(!repeated.execution.catchable);
        auto result=run(session,"g.read_all()",StopReason::Error);
        CHECK(result.execution.message=="read_all: file is not open"); CHECK(!result.execution.catchable);
        run(session,"g.open(\"r\")"); run(session,"g.close()");
        first=session.value("g");
        CHECK(session.finish().reason==StopReason::None);
        auto* box=first.heap_as<HandleBoxObject>();
        auto* table=static_cast<handles::HandleTable*>(box->table);
        CHECK(table->stats().live==0);
        // The embedding-held identity outlives VmSession safely; storage is pinned,
        // while finalization has already closed the resource context.
    }
    {
        VmSession session;run(session,"s:=ifstream("+quoted(p)+")");
        run(session,"line:=s.read_line()"); CHECK(string_view_of(session.value("line"))=="original");
        run(session,"s.close()"); run(session,"s.close()");
        auto closed=run(session,"s.read_line()",StopReason::Error);
        CHECK(closed.execution.code=="runtime.handle_closed"); CHECK(closed.execution.catchable);
        CHECK(session.finish().reason==StopReason::None);
    }
    {
        VmSession session;run(session,"f:=file("+quoted(p)+");f.open(\"rw\")");
        const auto handle=session.value("f");
        run(session,"throw error(\"primary\")",StopReason::Error);
        run(session,"text:=f.read_all()"); CHECK(string_view_of(session.value("text"))=="original\n");
        run(session,"f.close()"); CHECK(session.finish().reason==StopReason::None);
    }
    {
        VmSession session;
        run(session,"fn(temp()){f:=file("+quoted(p)+");f.open(\"rw\");f.write(\"unsaved\");throw error(\"primary\")};temp()",StopReason::Error);
        CHECK(session.finish().reason==StopReason::None);
        std::ifstream input(p);std::string contents((std::istreambuf_iterator<char>(input)),{});
        CHECK(contents=="original\n");
    }
    {
        VmSession session;
        run(session,"fn(temp()){f:=file("+quoted(p)+");f.open(\"rw\")};temp()",StopReason::Error);
        run(session,"tick:=1"); CHECK(session.finish().reason==StopReason::None);
    }
    {
        VmSession session;
        run(session,"f:=file("+quoted(p)+");f.open(\"rw\")");
        std::string output;auto refused=session.execute("f.close();a:=[f]","refusal",output);
        CHECK(!refused.admitted);CHECK(output.empty());
        run(session,"text:=f.read_all()");CHECK(string_view_of(session.value("text"))=="original\n");
        // R8: a persistent session closure may capture an open handle and
        // close it from a later input; the handle is not released at the end
        // of the defining input.
        auto captured=run(session,"fn(capture()){f.close()}");
        CHECK(captured.admitted);
        run(session,"capture()");
        auto closed=run(session,"f.read_all()",StopReason::Error);
        CHECK(closed.execution.message=="read_all: file is not open");
        CHECK(session.finish().reason==StopReason::None);
    }
    {
        VmSession session;run(session,"f:=file("+quoted(p)+");f.open(\"rw\");f.write(\"unsaved\")");
        CHECK(session.finish(true).reason==StopReason::None);
        std::ifstream input(p);std::string contents((std::istreambuf_iterator<char>(input)),{});
        CHECK(contents=="original\n");
    }
    {
        // R8: a session function/closure may capture an open handle in one
        // input, use it from later inputs (including after a runtime
        // Error), and close it once; the resource context stays open across
        // the defining input's completion.
        VmSession session;
        run(session,"f:=file("+quoted(p)+");f.open(\"r\")");
        run(session,"fn(readcap()){return f.read_line()}");
        run(session,"g:=()=>f.path()!=\"\"");
        run(session,"a:=readcap()");CHECK(string_view_of(session.value("a"))=="original");
        run(session,"b:=g()");CHECK(session.value("b").as_bool());
        run(session,"throw error(\"primary\")",StopReason::Error);
        run(session,"c:=g()");CHECK(session.value("c").as_bool());
        run(session,"f.close()");
        const auto handle=session.value("f");CHECK(handle.boxed_handle());
        CHECK(session.finish().reason==StopReason::None);
        auto* box=handle.heap_as<HandleBoxObject>();
        CHECK(static_cast<handles::HandleTable*>(box->table)->stats().live==0);
    }
    {
        // R8: a captured command handle survives input completion. Retained
        // aliases keep the old command while the closure reads the replaced
        // session cell.
        VmSession session;
        run(session,"c:=cmd(\"/bin/echo\").arg(\"hi\");d:=c");
        const auto command=session.value("c");
        CHECK(command.boxed_handle() && session.value("d").heap()==command.heap());
        run(session,"g:=()=>c.run()");
        run(session,"r:=g()");run(session,"s:=r.stdout");
        CHECK(string_view_of(session.value("s"))=="hi\n");
        run(session,"c=cmd(\"/bin/echo\").arg(\"bye\")");
        CHECK(session.value("d").heap()==command.heap());
        run(session,"old:=d.run()");run(session,"os:=old.stdout");
        CHECK(string_view_of(session.value("os"))=="hi\n");
        run(session,"newr:=g()");run(session,"ns:=newr.stdout");
        CHECK(string_view_of(session.value("ns"))=="bye\n");
        CHECK(session.finish().reason==StopReason::None);
    }
    {
        VmSession session;
        auto primary=run(session,"fn(temp()){f:=file("+quoted(p)+");f.open(\"rw\")};temp();throw error(\"primary\")",StopReason::Error);
        CHECK(primary.execution.message=="primary");
        auto obligation=run(session,"tick:=1",StopReason::Error);
        CHECK(obligation.execution.message.find("managed file left open")!=std::string::npos);
        run(session,"tick+=1");CHECK(session.finish().reason==StopReason::None);
    }
    {
        VmSession session;run(session,"anchor:=file("+quoted(p)+")");
        auto anchor=session.value("anchor");auto* box=anchor.heap_as<HandleBoxObject>();
        auto& table=*static_cast<handles::HandleTable*>(box->table);
        CHECK(table.stats().live==1);
        run(session,"fn(streamtemp()){s:=ofstream("+quoted(root/"out")+");s.write(\"committed\")};streamtemp()");
        CHECK(table.stats().live==1);CHECK(table.stats().cleaned==1);
        std::ifstream input(root/"out");std::string contents((std::istreambuf_iterator<char>(input)),{});
        CHECK(contents=="committed");CHECK(session.finish().reason==StopReason::None);
    }
#ifndef _WIN32
    {
        // Accepted CP17 Host seam, not a speculative script/job-control API.
        VmSession session;run(session,"anchor:=file("+quoted(p)+")");
        auto anchor=session.value("anchor");auto* box=anchor.heap_as<HandleBoxObject>();
        auto& table=*static_cast<handles::HandleTable*>(box->table);handles::ContextId owner=0;
        CHECK(table.owner_of(anchor,HandleKind::File,owner)==HandleStatus::Ok);
        const auto process_kind=host::register_process_kind(table);CHECK(process_kind==HandleStatus::Ok||process_kind==HandleStatus::KindRegistered);
        host::SpawnRequest request;host::SpawnStage stage;stage.program="sh";stage.args={"-c","sleep 20"};
        request.stages.push_back(std::move(stage));request.mode=host::OutputMode::Interactive;
        request.terminal=host::TerminalPolicy::Never;
        request.kill_after=host::Millis(5);request.post_kill_wait=host::Millis(2000);
        host::HostStatus status;host::HostError error;
        auto group=host::ProcessGroup::start(std::move(request),status,error);
        CHECK(status==host::HostStatus::Ok && group!=nullptr);
        Value process;
        CHECK(host::create_process_handle(table,owner,group,process)==HandleStatus::Ok);
        CHECK(process.boxed_handle());
        Value reference=process;  // a second VM reference to the same boxed counted handle
        run(session,"tick:=1");CHECK(group->state()==host::GroupState::Running);
        const auto result=session.finish(true);CHECK(result.reason==StopReason::None);
        CHECK(table.stats().live==0);CHECK(table.stats().pending_obligations==0);
        CHECK(table.stats().created==table.stats().cleaned);
        CHECK(table.stats().created==table.stats().settled);
    }
#endif
    return rt_test::finish("CP19 persistent CP17 resources");
}
