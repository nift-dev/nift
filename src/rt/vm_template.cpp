#include "rt/vm_template.h"
#include "rt/thread_owned.h"
#include <algorithm>
namespace nift::rt {
// Template executions admit no handle/parallel operations: one empty table per
// worker thread avoids per-page handle-table and transfer-map construction.
handles::HandleTable& template_handle_table() {
    return nift::tls::owned<handles::HandleTable>();
}
void Vm::initialize_template_stacks() {
    std::size_t initial = 64;
    if (!program_.protos.empty() && program_.protos.front())
        initial = std::max<std::size_t>(initial, program_.protos.front()->nregs + 1);
    stack_.resize(initial);
    global_ready_.resize(initial);
    frames_.reserve(8);
}
} // namespace nift::rt
