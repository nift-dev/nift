#include "CLI.h"
#ifdef _WIN32
#include <cstdio>
#include <fcntl.h>
#include <io.h>
#endif
#include "HostTrace.h"
#ifdef __linux__
#include <cstdio>
#include <cstring>
#include <limits.h>
#include <sys/mman.h>
#include <unistd.h>

namespace {
void trim_executable_mapping() {
    char self[PATH_MAX];
    const ssize_t length = readlink("/proc/self/exe", self, sizeof(self) - 1);
    if (length <= 0) return;
    self[length] = '\0';
    FILE* maps = std::fopen("/proc/self/maps", "r");
    if (!maps) return;
    char line[4096];
    while (std::fgets(line, sizeof(line), maps)) {
        unsigned long start = 0;
        unsigned long end = 0;
        char perms[8] = {0};
        char path[PATH_MAX] = {0};
        if (std::sscanf(line, "%lx-%lx %7s %*s %*s %*s %4095[^\n]",
                        &start, &end, perms, path) != 4) continue;
        if (perms[2] != 'x') continue;
        char* name = path;
        while (*name == ' ' || *name == '\t') ++name;
        if (std::strcmp(name, self) != 0) continue;
        madvise(reinterpret_cast<void*>(start), end - start, MADV_RANDOM);
        madvise(reinterpret_cast<void*>(start), end - start, MADV_DONTNEED);
    }
    std::fclose(maps);
}
} // namespace
#endif
int main(int argc, char** argv) {
    // Runtime 2.0 CP08: take over the trace descriptor before any file opens.
    nift::trace::initialize();
#ifdef __linux__
    trim_executable_mapping();
#endif
#ifdef _WIN32
    // A native Windows binary gets text-mode stdio by default, which turns
    // every '\n' written to a pipe/console into '\r\n'. That breaks exact
    // stdout comparisons in scripted/tooling contexts (and Nift's own tests)
    // which expect '\n' like every other platform. Use binary mode so output
    // is byte-identical to POSIX.
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
    _setmode(_fileno(stderr), _O_BINARY);
#endif
    return run_cli(argc, argv);
}