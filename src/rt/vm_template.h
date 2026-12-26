#pragma once
// CP24 template invocation VM setup: shared empty handle table and stack sizing.
#include "rt/vm.h"
namespace nift::rt {
handles::HandleTable& template_handle_table();
}
