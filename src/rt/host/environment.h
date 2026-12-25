#pragma once
// Borrowed environment service for an execution's Host context. No VM/page
// state is retained by code; a null service keeps process-environment semantics.
#include "nift/host_result.h"

namespace nift::rt::host {
struct Environment {
    const void* context = nullptr;
    nift::HostResult (*lookup)(const void*, const std::string&) = nullptr;
};
}
