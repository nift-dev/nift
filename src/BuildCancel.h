#pragma once
// Safe build cancellation (v4.24): a first SIGINT/SIGTERM (or Windows
// Ctrl+C/Ctrl+Break) requests a cooperative cancel; a second signal terminates
// immediately, leaving .nift/.unfinished for conservative recovery.
//
// Keep this header-only: core CLI, parser and process translation units use it
// without adding a new link dependency to the reduced/embedded test targets.
#include <algorithm>
#include <chrono>
#include <csignal>
#include <thread>
#ifndef _WIN32
#include <cerrno>
#include <unistd.h>
#else
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace build_cancel {

#ifndef _WIN32
inline volatile std::sig_atomic_t g_requests = 0;
inline volatile std::sig_atomic_t g_signal_number = 0;
inline volatile std::sig_atomic_t g_active = 0;
inline struct sigaction g_old_int {};
inline struct sigaction g_old_term {};
inline bool g_installed = false;

inline void handle_signal(int signo) {
    const int saved_errno = errno;
    if (g_requests == 0) {
        g_signal_number = signo;
        g_requests = 1;
    } else {
        ::_exit(128 + signo);
    }
    errno = saved_errno;
}
#else
inline volatile LONG g_requests = 0;
inline volatile LONG g_signal_code = 0;
inline volatile LONG g_active = 0;
inline bool g_installed = false;

inline BOOL WINAPI handle_console(DWORD type) {
    if (type == CTRL_C_EVENT || type == CTRL_BREAK_EVENT || type == CTRL_CLOSE_EVENT) {
        const LONG code = type == CTRL_CLOSE_EVENT ? 143 : 130;
        if (InterlockedIncrement(&g_requests) == 1) {
            InterlockedExchange(&g_signal_code, code);
            return TRUE;
        }
        TerminateProcess(GetCurrentProcess(), static_cast<UINT>(code));
        return TRUE;
    }
    return FALSE;
}
#endif

inline void reset() {
#ifndef _WIN32
    g_requests = 0;
    g_signal_number = 0;
#else
    InterlockedExchange(&g_requests, 0);
    InterlockedExchange(&g_signal_code, 0);
#endif
}

inline bool active() {
#ifndef _WIN32
    return g_active != 0;
#else
    return g_active != 0;
#endif
}

inline bool requested() {
#ifndef _WIN32
    return g_requests != 0;
#else
    return g_requests != 0;
#endif
}

inline int exit_code() {
#ifndef _WIN32
    return g_signal_number > 0 ? 128 + static_cast<int>(g_signal_number) : 130;
#else
    const LONG code = g_signal_code;
    return code > 0 ? static_cast<int>(code) : 130;
#endif
}

inline bool install() {
#ifndef _WIN32
    struct sigaction action {};
    action.sa_handler = handle_signal;
    sigemptyset(&action.sa_mask);
    action.sa_flags = SA_RESTART;
    if (::sigaction(SIGINT, &action, &g_old_int) != 0) return false;
    if (::sigaction(SIGTERM, &action, &g_old_term) != 0) {
        ::sigaction(SIGINT, &g_old_int, nullptr);
        return false;
    }
    g_installed = true;
    return true;
#else
    if (!SetConsoleCtrlHandler(handle_console, TRUE)) return false;
    g_installed = true;
    return true;
#endif
}

inline void restore() {
    if (!g_installed) return;
#ifndef _WIN32
    ::sigaction(SIGINT, &g_old_int, nullptr);
    ::sigaction(SIGTERM, &g_old_term, nullptr);
#else
    SetConsoleCtrlHandler(handle_console, FALSE);
#endif
    g_installed = false;
}

inline void force_abort() {
#ifndef _WIN32
    ::_exit(exit_code());
#else
    TerminateProcess(GetCurrentProcess(), static_cast<UINT>(exit_code()));
#endif
}

inline bool interruptible_sleep_ms(long long milliseconds) {
    if (milliseconds <= 0) return !requested();
    auto remaining = std::chrono::milliseconds(milliseconds);
    while (remaining.count() > 0) {
        if (requested()) return false;
        const auto chunk = std::min(remaining, std::chrono::milliseconds(10));
        std::this_thread::sleep_for(chunk);
        remaining -= chunk;
    }
    return !requested();
}

// Installed by the CLI around `nift build` (including targeted/--all/--repair).
// build --auto installs its own watcher-stop handler after this scope and thus
// keeps its existing "finish current pass, then stop cleanly" contract.
class Scope {
public:
    Scope() {
        reset();
        g_active = 1;
        install();
    }
    ~Scope() {
        restore();
#ifndef _WIN32
        g_active = 0;
#else
        InterlockedExchange(&g_active, 0);
#endif
        reset();
    }
    Scope(const Scope&) = delete;
    Scope& operator=(const Scope&) = delete;
};

} // namespace build_cancel
