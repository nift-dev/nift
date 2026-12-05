#include "rt/host/path.h"

#include <cstdlib>
#include <functional>
#include <string>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#endif

namespace nift::rt::host {

namespace fs = std::filesystem;

std::string Resolved::trace_path() const {
    // Resolution already produces absolute, normal paths; adopted ones are
    // spelled the same way here (legacy trace_path).
    if (path.is_absolute() && path == path.lexically_normal()) return path.generic_string();
    std::error_code ec;
    const fs::path absolute = fs::absolute(path, ec);
    return (ec ? path : absolute).lexically_normal().generic_string();
}


namespace {
#ifdef _WIN32
// FileSystem.cpp's handle-based resolution: MinGW's weakly_canonical does not
// reliably follow native reparse points (junctions/symlinks). Kept local
// because the Host-layer unit links no FileSystem.cpp.
bool windows_resolved_path(const fs::path& path, fs::path& resolved) {
    fs::path existing = path;
    fs::path suffix;
    while (!existing.empty()) {
        HANDLE handle = CreateFileW(existing.c_str(), 0,
                                    FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                    nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
        if (handle != INVALID_HANDLE_VALUE) {
            const DWORD flags = FILE_NAME_NORMALIZED | VOLUME_NAME_DOS;
            const DWORD required = GetFinalPathNameByHandleW(handle, nullptr, 0, flags);
            if (required == 0) { CloseHandle(handle); return false; }
            std::vector<wchar_t> buffer(static_cast<std::size_t>(required) + 1);
            const DWORD length = GetFinalPathNameByHandleW(handle, buffer.data(),
                                                            static_cast<DWORD>(buffer.size()), flags);
            CloseHandle(handle);
            if (length == 0 || length >= buffer.size()) return false;
            std::wstring final_path(buffer.data(), length);
            if (final_path.rfind(L"\\\\?\\UNC\\", 0) == 0)
                final_path = L"\\\\" + final_path.substr(8);
            else if (final_path.rfind(L"\\\\?\\", 0) == 0)
                final_path.erase(0, 4);
            resolved = (fs::path(std::move(final_path)) / suffix).lexically_normal();
            return true;
        }
        const DWORD open_error = GetLastError();
        if (open_error != ERROR_FILE_NOT_FOUND && open_error != ERROR_PATH_NOT_FOUND) return false;
        // A dangling reparse point also reports a missing target when followed.
        handle = CreateFileW(existing.c_str(), 0,
                             FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                             nullptr, OPEN_EXISTING,
                             FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
        if (handle != INVALID_HANDLE_VALUE) { CloseHandle(handle); return false; }
        const DWORD reparse_error = GetLastError();
        if (reparse_error != ERROR_FILE_NOT_FOUND && reparse_error != ERROR_PATH_NOT_FOUND) return false;
        const fs::path parent = existing.parent_path();
        if (parent.empty() || parent == existing) return false;
        suffix = existing.filename() / suffix;
        existing = parent;
    }
    return false;
}
#endif

// The configured-root policy stays self-contained (the Host layer's unit
// builds link no build-engine sources). Lexical escape first (POSIX), then
// the platform's canonical/reparse-resolved paths so symlinks, junctions and
// directory aliases cannot leave the root.
bool within(const fs::path& base, const fs::path& candidate) {
    const fs::path normalized_base = fs::absolute(base).lexically_normal();
    const fs::path normalized_candidate = fs::absolute(candidate).lexically_normal();
#ifndef _WIN32
    const fs::path lexical_relative = normalized_candidate.lexically_relative(normalized_base);
    if (lexical_relative.empty()) {
        if (normalized_candidate != normalized_base) return false;
    } else if (*lexical_relative.begin() == "..") {  // rt-lint: allow-string-compare cold path resolution
        return false;
    }
#endif
    fs::path canonical_base;
    fs::path canonical_candidate;
#ifdef _WIN32
    if (!windows_resolved_path(normalized_base, canonical_base) ||
        !windows_resolved_path(normalized_candidate, canonical_candidate)) return false;
#else
    std::error_code error;
    canonical_base = fs::weakly_canonical(normalized_base, error);
    if (error) return false;
    canonical_candidate = fs::weakly_canonical(normalized_candidate, error);
    if (error) return false;
#endif
    const fs::path relative = canonical_candidate.lexically_relative(canonical_base);
    if (relative.empty()) return canonical_candidate == canonical_base;
    return *relative.begin() != "..";  // rt-lint: allow-string-compare cold path resolution
}
} // namespace

PathPolicy policy_from_environment(bool standalone, std::filesystem::path base) {
    PathPolicy policy;
    policy.standalone = standalone;
    policy.base = std::move(base);
    const char* configured = std::getenv("NIFT_FS_ROOT");
    if (!configured || !*configured) return policy;
    std::error_code error;
    fs::path root = fs::absolute(configured, error).lexically_normal();
    if (!error) {
        const fs::path canonical = fs::weakly_canonical(root, error);
        if (!error) root = canonical.lexically_normal();
    }
#if defined(NIFT_HOST_MUTANT) && NIFT_HOST_MUTANT == 5
    (void)root;
#else
    const fs::path root_copy = root;
    policy.allow = [root_copy](const fs::path& candidate, std::string& reason) {
        if (within(root_copy, candidate)) return true;
        reason = "path escapes configured filesystem root: " + candidate.generic_string();
        return false;
    };
#endif
    return policy;
}

HostStatus resolve_path(const PathPolicy& policy, std::string_view raw, std::string_view builtin, Resolved& out,
                        HostError& error, PathSemantics semantics) {
    out.spelled = std::string(raw);
    out.open_path.clear();
    std::string expanded(raw);
    if (policy.standalone && !expanded.empty() && expanded[0] == '~' &&
        (expanded.size() == 1 || expanded[1] == '/' || expanded[1] == '\\')) {
        auto lookup = [&](const char* name) -> const char* {
            return policy.getenv ? policy.getenv(name) : std::getenv(name);
        };
        const char* home = lookup("HOME");
#ifdef _WIN32
        if (!home) home = lookup("USERPROFILE");
#endif
        if (home) expanded = std::string(home) + expanded.substr(1);
    }
    fs::path path(expanded);
    if (path.is_relative()) {
        const fs::path base = policy.base.empty() ? fs::current_path() : policy.base;
        path = base / path;
    }
    if (semantics == PathSemantics::Os) {
        out.open_path = fs::absolute(path);
        std::error_code ec;
        fs::path canonical = fs::weakly_canonical(out.open_path, ec);
        out.path = ec ? out.open_path : canonical;
    } else {
        out.path = fs::absolute(path).lexically_normal();
    }
    if (policy.allow) {
        std::string reason;
        if (!policy.allow(out.path, reason))
            return make_error(error, "runtime.invalid_operation", std::string(builtin) + ": " + reason);
    }
    return HostStatus::Ok;
}

} // namespace nift::rt::host
