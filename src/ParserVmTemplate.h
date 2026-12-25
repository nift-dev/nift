#pragma once
// CP24 explicit website routing. Caller checks the off switch before entry.
#include <filesystem>
#include <string_view>
class RenderHost;
struct TrackedInfo;
struct RenderResult;
struct RenderSource;
namespace nift::detail {
bool render_template_on_vm(RenderHost& host, TrackedInfo& tracked, RenderResult& result,
                           std::string_view source, const std::filesystem::path& identity,
                           const RenderSource* page, bool require_content, bool observing,
                           bool restricted_paths, bool source_is_page = false,
                           bool* fallback = nullptr);
}
