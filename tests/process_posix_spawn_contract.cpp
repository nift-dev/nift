// Dedicated contract for the Linux posix_spawn fast path (TaskRunner's
// single-command, path-based, non-capture execution). Built WITHOUT
// NIFT_PROCESS_TEST_HOOKS so the fast path is active. Every case compares the
// fast path against the fork-based implementation's observable semantics.
#include "Proc.h"
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <unistd.h>
namespace fs = std::filesystem;

static int failures = 0;
static void check(bool ok, const std::string& what) {
    if (!ok) { std::cerr << "FAIL: " << what << "\n"; ++failures; }
}
static std::string slurp(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), {});
}
static int run_self_mode(const char* mode) {
    if (!std::strcmp(mode, "emit")) {
        const char* v = std::getenv("NIFT_SPAWN_TEST");
        std::cout << (v ? v : "<unset>") << "\n";
        std::cerr << "err\n";
        return 7;
    }
    if (!std::strcmp(mode, "pgrp")) {
        std::cout << (::getpgrp() == ::getpid() ? "self-group" : "other-group") << "\n";
        return 0;
    }
    if (!std::strcmp(mode, "cwd")) {
        std::cout << fs::current_path().string() << "\n";
        return 0;
    }
    if (!std::strcmp(mode, "echo")) {
        std::cout << std::cin.rdbuf();
        return 0;
    }
    return 2;
}
int main(int argc, char** argv) {
    if (argc > 1) return run_self_mode(argv[1]);
    const std::string self = fs::absolute(argv[0]).string();
    const fs::path dir = fs::temp_directory_path() / ("nift-posix-spawn-" + std::to_string(::getpid()));
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir);

    auto run_case = [&](bool fast, const fs::path& prefix) {
        ProcessSpec spec;
        spec.program = self;
        spec.args = {"emit"};
        spec.cwd = dir;
        spec.env["NIFT_SPAWN_TEST"] = fast ? "fast-env" : "fork-env";
        spec.stdout_path = prefix.string() + ".out";
        spec.stderr_path = prefix.string() + ".err";
        spec.use_posix_spawn = fast;
        const ProcessResult r = nift_run_process(spec, false, false);
        check(r.launched && r.exit_code == 7 && r.error.empty(), "basic exit/launch contract " + prefix.string());
        check(slurp(dir / (prefix.string() + ".out")) == (fast ? "fast-env\n" : "fork-env\n"),
              "environment/relative stdout contract " + prefix.string());
        check(slurp(dir / (prefix.string() + ".err")) == "err\n", "relative stderr contract " + prefix.string());
        // Append semantics with relative path and cwd.
        spec.args = {"cwd"};
        spec.append_stdout = true;
        const ProcessResult a = nift_run_process(spec, false, false);
        check(a.launched && a.exit_code == 0, "append cwd contract " + prefix.string());
        const std::string appended = slurp(dir / (prefix.string() + ".out"));
        const std::string prefix_expected = fast ? "fast-env\n" : "fork-env\n";
        std::string cwd_line = appended.size() > prefix_expected.size() ? appended.substr(prefix_expected.size()) : "";
        while (!cwd_line.empty() && (cwd_line.back() == '\n' || cwd_line.back() == '\r')) cwd_line.pop_back();
        check(appended.rfind(prefix_expected, 0) == 0 && !cwd_line.empty() &&
              fs::equivalent(fs::path(cwd_line), dir),
              "relative cwd/append contract " + prefix.string());
        // Own process group.
        ProcessSpec group = spec;
        group.args = {"pgrp"};
        group.stdout_path = prefix.string() + ".pgrp";
        group.append_stdout = false;
        group.own_process_group = true;
        const ProcessResult g = nift_run_process(group, false, false);
        check(g.launched && g.exit_code == 0 && slurp(dir / (prefix.string() + ".pgrp")) == "self-group\n",
              "process group contract " + prefix.string());
        // Relative stdin redirect.
        { std::ofstream f(dir / (prefix.string() + ".in")); f << "stdin-payload"; }
        ProcessSpec in;
        in.program = self; in.args = {"echo"}; in.cwd = dir;
        in.stdin_path = prefix.string() + ".in";
        in.stdout_path = prefix.string() + ".echo";
        in.use_posix_spawn = fast;
        const ProcessResult e = nift_run_process(in, false, false);
        check(e.launched && e.exit_code == 0 && slurp(dir / (prefix.string() + ".echo")) == "stdin-payload",
              "relative stdin/stdout contract " + prefix.string());
        return r;
    };
    run_case(false, "fork");
    run_case(true, "spawn");
    check(std::getenv("NIFT_SPAWN_TEST") == nullptr, "parent environment unchanged");

    // Missing absolute executable: fast path must fall back to fork semantics.
    auto run_missing = [&](bool fast) {
        ProcessSpec spec; spec.program = (dir / "no-such-executable").string();
        spec.use_posix_spawn = fast;
        return nift_run_process(spec, false, false);
    };
    const ProcessResult fm = run_missing(false), sm = run_missing(true);
    check(!fm.launched && !sm.launched && fm.exit_code == sm.exit_code && fm.exit_code == 127 &&
          fm.error == sm.error && !fm.error.empty(), "missing executable fallback semantics");

    // ENOEXEC script without shebang: both paths use the interpreter fallback.
    const fs::path script = dir / "plain-script";
    { std::ofstream f(script); f << "printf prepared\n"; }
    fs::permissions(script, fs::perms::owner_all);
    auto run_script = [&](bool fast) {
        ProcessSpec spec; spec.program = script.string(); spec.cwd = dir;
        spec.stdout_path = fast ? "script-spawn.out" : "script-fork.out";
        spec.use_posix_spawn = fast;
        return nift_run_process(spec, false, false);
    };
    const ProcessResult fs1 = run_script(false), ss1 = run_script(true);
    check(fs1.launched && ss1.launched && fs1.exit_code == 0 && ss1.exit_code == 0 &&
          slurp(dir / "script-fork.out") == "prepared" && slurp(dir / "script-spawn.out") == "prepared",
          "ENOEXEC script fallback semantics");

    // Missing shebang interpreter: identical fail-closed reporting.
    const fs::path bad = dir / "bad-interpreter";
    { std::ofstream f(bad); f << "#!/nonexistent/nift-interpreter\n"; }
    fs::permissions(bad, fs::perms::owner_all);
    auto run_bad = [&](bool fast) {
        ProcessSpec spec; spec.program = bad.string(); spec.cwd = dir; spec.use_posix_spawn = fast;
        return nift_run_process(spec, false, false);
    };
    const ProcessResult fb = run_bad(false), sb = run_bad(true);
    check(!fb.launched && !sb.launched && fb.exit_code == sb.exit_code && fb.error == sb.error &&
          fb.error.find("interpreter not found") != std::string::npos,
          "missing interpreter fallback semantics");

    // PATH lookup (no slash) must stay on fork semantics even when the flag is set.
    const fs::path tool = dir / "path-tool";
    { std::ofstream f(tool); f << "printf path-ok\n"; }
    fs::permissions(tool, fs::perms::owner_all);
    auto run_path = [&](bool fast) {
        ProcessSpec spec; spec.program = "path-tool"; spec.cwd = dir;
        spec.env["PATH"] = dir.string();
        spec.stdout_path = fast ? "path-spawn.out" : "path-fork.out";
        spec.use_posix_spawn = fast;
        return nift_run_process(spec, false, false);
    };
    const ProcessResult fp = run_path(false), sp = run_path(true);
    check(fp.launched && sp.launched && fp.exit_code == 0 && sp.exit_code == 0 &&
          slurp(dir / "path-fork.out") == "path-ok" && slurp(dir / "path-spawn.out") == "path-ok",
          "PATH lookup fallback semantics");

    fs::remove_all(dir, ec);
    if (failures) { std::cerr << failures << " posix_spawn contract failures\n"; return 1; }
    std::cout << "process posix_spawn contract PASS\n";
    return 0;
}
