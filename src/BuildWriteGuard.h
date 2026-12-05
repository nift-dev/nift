#pragma once
// feature-host-deps (D-031): during a website build, script writes may not
// touch the project's .nift/ metadata or another tracked page's output. The
// guard is engine-neutral: the legacy Parser and a VM build-context WriteGuard
// call this one implementation, so ownership cannot differ by engine.
#include "FileSystem.h"
#include "RenderHost.h"

#include <filesystem>
#include <string>
#include <vector>

namespace nift::build {

inline bool guard_write(const RenderHost& host, const std::string& tracked_name,
                        const std::string& operation, const std::filesystem::path& path,
                        bool removes, std::string& error) {
    if (host.root().empty()) return true;
    // Resolve with filesystem semantics so `..`, symlinked directories and
    // alternative spellings name the same file: the canonical parent plus the
    // final name (what an unlink/rename replaces), and, for writes that
    // follow a final symlink (copy_file, ofstream, touch, save's target
    // lookup), the fully resolved path too. Checked immediately before the
    // operation; a change between the check and the write is not prevented
    // (documented race, no transactional redesign).
    std::error_code ignored;
    const std::filesystem::path absolute = std::filesystem::absolute(path, ignored).lexically_normal();
    std::vector<std::filesystem::path> candidates;
    const std::filesystem::path parent = std::filesystem::weakly_canonical(absolute.parent_path(), ignored);
    candidates.push_back(ignored ? absolute : (parent / absolute.filename()).lexically_normal());
    if (!removes) {
        std::error_code resolve_error;
        const std::filesystem::path resolved = std::filesystem::weakly_canonical(absolute, resolve_error);
        if (!resolve_error && resolved != candidates.front()) candidates.push_back(resolved);
    }
    std::error_code root_error;
    const std::filesystem::path metadata =
        std::filesystem::weakly_canonical(host.root() / ".nift", root_error);
    for (const auto& candidate : candidates) {
        if (filesystem::path_within(
                root_error ? (host.root() / ".nift").lexically_normal() : metadata, candidate)) {
            error = operation + ": refusing to write Nift build metadata during a build: " +
                    path.generic_string();
            return false;
        }
        if (const auto owner = host.output_owner(candidate); owner && *owner != tracked_name) {
            error = operation + ": refusing to " + (removes ? "remove" : "overwrite") +
                    " the build output of tracked page '" + *owner + "' during a build: " +
                    path.generic_string();
            return false;
        }
    }
    return true;
}

} // namespace nift::build
