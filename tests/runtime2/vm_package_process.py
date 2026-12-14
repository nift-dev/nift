#!/usr/bin/env python3
"""Package-compatible synchronous process calls under VM defaults and legacy."""
import argparse
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--nift", type=Path, required=True)
    binary = parser.parse_args().nift.resolve()
    executable = Path(sys.executable)
    with tempfile.TemporaryDirectory(prefix="nift-package-process-") as scratch:
        root = Path(scratch)
        allowed = root / "allowed"
        allowed.mkdir()
        program = allowed / "main.f"
        stats = allowed / "vm.jsonl"
        fixture = allowed / "child.py"
        fixture.write_text(
            'import pathlib, sys\n'
            'with pathlib.Path("launches").open("a") as output: output.write("child\\n")\n'
            'print("|".join(sys.argv[1:]))\n', encoding="utf-8")
        launcher = json.dumps(executable.name)
        base = {k: v for k, v in os.environ.items() if not k.startswith("NIFT_")}
        base["PATH"] = str(executable.parent) + os.pathsep + base["PATH"]
        if os.name != "nt":
            # The command-not-found case below asserts 127. An inherited PATH
            # entry that the current user cannot search (for example root's
            # ~/bin when the suite runs under an unprivileged CI user) makes
            # execve report permission denied (126) instead, so keep only
            # searchable directories: the probe is a missing command, not an
            # unreadable PATH entry. A genuine file-level EACCES stays a
            # separate 126 control below.
            base["PATH"] = os.pathsep.join(
                entry for entry in base["PATH"].split(os.pathsep)
                if entry and os.path.isdir(entry) and os.access(entry, os.X_OK))

        def run(source, imported=True, **settings):
            if imported:
                lines = source.splitlines()
                helpers = "\n".join(line for line in lines if line.startswith("fn("))
                body = "\n".join(line for line in lines if not line.startswith("fn("))
                (allowed / "process_helpers.f").write_text(
                    f"{helpers}\nfn(exercise()) {{\n{body}\n}}\nexport(exercise)\n", encoding="utf-8")
                source = 'import("./process_helpers.f")\nexercise()\n'
            program.write_text(source, encoding="utf-8")
            stats.unlink(missing_ok=True)
            proc = subprocess.run([str(binary), program.name], cwd=allowed, capture_output=True,
                                  text=True, timeout=45, env={**base, "NIFT_VM_STATS": str(stats), **settings})
            rows = [json.loads(raw) for raw in stats.read_text().splitlines()] if stats.exists() else []
            return proc, rows[-1] if rows else {}

        script = (
            'fn(operand_marker(v)) { print(v); return v }\n'
            'items := ["first", "has space"]\n'
            f'r := run({launcher}, "child.py", ...items, operand_marker("last"))\n'
            'print(r.exit_code)\nprint(r.launched)\nprint(r.stdout.trim())\n'
            f's := cmd({launcher}, "child.py", ["written", "in order"]).stdout("result.txt").run()\n'
            'print(s.exit_code)\nprint(s.stdout == "")\n'
        )
        for mode in ({}, {"NIFT_VM": "0"}):
            (allowed / "launches").unlink(missing_ok=True)
            proc, row = run(script, **mode)
            assert (proc.returncode, proc.stdout, proc.stderr) == (
                0, "last\n0\ntrue\nfirst|has space|last\n0\ntrue\n", ""
            ), (mode, proc, row)
            if not mode:
                assert (row.get("vm_executions"), row.get("legacy_executions")) == (1, 0), row
            assert (allowed / "launches").read_text() == "child\nchild\n"
            assert (allowed / "result.txt").read_text() == "written|in order\n"

        (allowed / "launches").unlink()
        (allowed / "runner.f").write_text(
            'struct(ArgvRunner) {\n'
            f'fn(launch_with(args)) {{ return run({launcher}, "child.py", ...args) }}\n'
            '}\nexport(ArgvRunner)\n', encoding="utf-8")
        method = (
            'import("./runner.f")\nr := ArgvRunner()\n'
            'report := r.launch_with(["one", "two words"])\nprint(report.stdout.trim())\n'
        )
        for mode in ({}, {"NIFT_VM": "0"}):
            proc, row = run(method, imported=False, **mode)
            assert (proc.returncode, proc.stdout, proc.stderr) == (0, "one|two words\n", ""), (proc, row)
            if not mode:
                assert (row.get("vm_executions"), row.get("legacy_executions")) == (1, 0), row
            assert (allowed / "launches").read_text() == "child\n"
            (allowed / "launches").unlink(missing_ok=True)

        entry = (
            f'r := run({launcher}, "child.py", "entry")\n'
            'print(r.exit_code)\nprint(r.launched)\nprint(r.stdout.trim())\nprint(r.stderr == "")\n'
        )
        for mode in ({}, {"NIFT_VM": "0"}):
            proc, row = run(entry, imported=False, **mode)
            assert (proc.returncode, proc.stdout, proc.stderr) == (0, "0\ntrue\nentry\ntrue\n", ""), (mode, proc, row)
            if not mode:
                assert (row.get("vm_executions"), row.get("legacy_executions")) == (1, 0), row
            assert (allowed / "launches").read_text() == "child\n"
            (allowed / "launches").unlink(missing_ok=True)

        missing = (
            'r := run("nift-command-does-not-exist-r2")\n'
            'print(r.exit_code)\nprint(r.launched)\nprint(r.stdout == "")\nprint(r.stderr == "")\n'
        )
        for mode in ({}, {"NIFT_VM": "0"}):
            proc, row = run(missing, imported=False, **mode)
            assert (proc.returncode, proc.stdout, proc.stderr) == (0, "127\nfalse\ntrue\ntrue\n", ""), (mode, proc, row)
            if not mode:
                assert (row.get("vm_executions"), row.get("legacy_executions")) == (1, 0), row

        short_circuit = (
            'fn(later_operand()) { print("unexpected operand"); return "late" }\n'
            'print("before")\n'
            f'run({launcher}, "child.py", later_operand())\n'
        )
        vm, row = run(short_circuit, imported=False, NIFT_NO_PROCESS="1")
        legacy, _ = run(short_circuit, imported=False, NIFT_VM="0", NIFT_NO_PROCESS="1")
        assert (vm.returncode, vm.stdout, vm.stderr) == (
            legacy.returncode, legacy.stdout, legacy.stderr) == (1, "before\n", vm.stderr), (vm, legacy)
        assert "external process execution disabled" in vm.stderr and "unexpected operand" not in vm.stdout, vm
        assert (row.get("outcome"), row.get("vm_executions"), row.get("legacy_executions")) == (
            "vm-error", 1, 0), row
        assert not (allowed / "launches").exists()

        proc, _ = run(script, NIFT_NO_PROCESS="1")
        assert proc.returncode == 1 and not proc.stdout and "external process execution disabled" in proc.stderr, proc
        assert not (allowed / "launches").exists()

        for mode in ({}, {"NIFT_VM": "0"}):
            invalid = (
                'fn(later_operand()) { print("unexpected operand"); return "late" }\n'
                f'run({launcher}, [{{"invalid": true}}], later_operand())\n'
            )
            proc, row = run(invalid, imported=False, **mode)
            assert proc.returncode == 1 and not proc.stdout and "run: arguments must be scalar" in proc.stderr, proc
            if not mode:
                assert (row.get("outcome"), row.get("vm_executions"), row.get("legacy_executions")) == (
                    "vm-error", 1, 0), row
            assert not (allowed / "launches").exists()

        redirect = (
            'fn(output_path()) { print("path evaluated"); return "../escaped.txt" }\n'
            f'cmd({launcher}, "child.py").stdout(output_path()).run()\n'
        )
        proc, _ = run(redirect, NIFT_NO_PROCESS="1", NIFT_FS_ROOT=str(allowed))
        assert (proc.returncode, proc.stdout) == (1, "path evaluated\n"), proc
        assert "external process execution disabled" in proc.stderr, proc
        proc, _ = run(redirect, NIFT_FS_ROOT=str(allowed))
        assert proc.returncode == 1 and "path escapes configured filesystem root" in proc.stderr, proc
        assert not (root / "escaped.txt").exists() and not (allowed / "launches").exists()

        (allowed / "over_limit.py").write_text(
            'import pathlib, time\n'
            'print("output past the limit", flush=True)\n'
            'time.sleep(3)\n'
            'pathlib.Path("late-marker").touch()\n', encoding="utf-8")
        proc, _ = run(f'run({launcher}, "over_limit.py")\n', NIFT_READ_LIMIT="4")
        assert proc.returncode == 1 and "exceeds the read limit of 4 bytes" in proc.stderr, proc
        assert not (allowed / "late-marker").exists()

        # R2: computed executables and first-class cmd() values execute on the VM.
        computed = 'program := "echo"\nr := run(program, "hi")\nprint(r.stdout.trim())\n'
        for imported in (True, False):
            for mode in ({}, {"NIFT_VM": "0"}):
                proc, row = run(computed, imported=imported, **mode)
                assert (proc.returncode, proc.stdout, proc.stderr) == (0, "hi\n", ""), (imported, mode, proc)
                if not mode:
                    assert (row.get("vm_executions"), row.get("legacy_executions")) == (1, 0), row

        (allowed / "launches").unlink(missing_ok=True)
        command_value = (
            f'c := cmd({launcher}, "child.py", "stored")\n'
            'a := c.run()\n'
            'b := c.run()\n'
            'print(a.stdout.trim())\nprint(b.stdout.trim())\n'
        )
        for imported in (True, False):
            for mode in ({}, {"NIFT_VM": "0"}):
                (allowed / "launches").unlink(missing_ok=True)
                proc, row = run(command_value, imported=imported, **mode)
                assert (proc.returncode, proc.stdout, proc.stderr) == (0, "stored\nstored\n", ""), (
                    imported, mode, proc)
                if not mode:
                    assert (row.get("vm_executions"), row.get("legacy_executions")) == (1, 0), row
                assert (allowed / "launches").read_text() == "child\nchild\n"

        # arg/spread mutate the same builder identity (a Runtime 2.0 addition).
        for imported in (True, False):
            (allowed / "launches").unlink(missing_ok=True)
            proc, row = run(
                f'c := cmd({launcher}, "child.py")\n'
                'c.arg("one").spread(["two words", "three"])\n'
                'print(c.run().stdout.trim())\n', imported=imported)
            assert (proc.returncode, proc.stdout, proc.stderr) == (
                0, "one|two words|three\n", ""), (imported, proc)
            assert (row.get("vm_executions"), row.get("legacy_executions")) == (1, 0), row

        if os.name != "nt":
            # Pipelines, redirection and legacy-compatible builder methods.
            pipeline = (
                'r := cmd("printf", "x").pipe(cmd("cat")).pipe(cmd("tr", "x", "y")).run()\n'
                'print(r.stdout)\nprint(r.exit_code)\nprint(r.stages.length())\n'
            )
            for mode in ({}, {"NIFT_VM": "0"}):
                proc, row = run(pipeline, imported=False, **mode)
                assert (proc.returncode, proc.stdout, proc.stderr) == (0, "y\n0\n3\n", ""), (mode, proc)
                if not mode:
                    assert (row.get("vm_executions"), row.get("legacy_executions")) == (1, 0), row
            partial = (
                'r := cmd("true").pipe(cmd("definitely-missing-r2")).pipe(cmd("cat")).run()\n'
                'print(r.launched)\nprint(r.exit_code)\n'
                'print(r.stages[1].launched)\nprint(r.stages[1].exit_code)\n'
                'print(r.stages[1].error)\n'
            )
            proc, _ = run(partial, imported=False)
            assert (proc.returncode, proc.stdout, proc.stderr) == (
                0, "true\n0\nfalse\n127\nexecutable not found: definitely-missing-r2\n", ""), proc
            redirection = (
                'cmd("printf", "one").stdout("red.txt").run()\n'
                'cmd("printf", "two").stdout("red.txt", "append").run()\n'
                'cmd("sh", "-c", "printf in").stdin("in.txt").run()\n'
                'cmd("sh", "-c", "printf err >&2").stderr("err.txt").run()\n'
                'cmd("sh", "-c", "printf merged; printf bad >&2").stderr_to_stdout().run()\n'
                'print(open("red.txt"))\nprint(open("err.txt"))\n'
            )
            (allowed / "in.txt").write_text("ignored\n", encoding="utf-8")
            for mode in ({}, {"NIFT_VM": "0"}):
                for name in ("red.txt", "err.txt"):
                    (allowed / name).unlink(missing_ok=True)
                if mode:
                    proc, _ = run(redirection, imported=False, **mode)
                    # The legacy engine does not know the R2-only stderr_to_stdout/stdin_text spellings.
                    assert proc.returncode == 1 and "stderr_to_stdout" in proc.stderr, proc
                    continue
                proc, row = run(redirection, imported=False, **mode)
                assert (proc.returncode, proc.stdout, proc.stderr) == (0, "onetwo\nerr\n", ""), proc
                assert (row.get("vm_executions"), row.get("legacy_executions")) == (1, 0), row
            legacy_redirection = (
                'cmd("printf", "one").stdout("red.txt").run()\n'
                'cmd("printf", "two").stdout("red.txt", "append").run()\n'
                'cmd("sh", "-c", "echo ignored").stdin("in.txt").run()\n'
                'cmd("sh", "-c", "printf err >&2").stderr("err.txt").run()\n'
                'print(open("red.txt"))\nprint(open("err.txt"))\n'
            )
            for mode in ({}, {"NIFT_VM": "0"}):
                for name in ("red.txt", "err.txt"):
                    (allowed / name).unlink(missing_ok=True)
                proc, row = run(legacy_redirection, imported=False, **mode)
                assert (proc.returncode, proc.stdout, proc.stderr) == (0, "onetwo\nerr\n", ""), (mode, proc)
                if not mode:
                    assert (row.get("vm_executions"), row.get("legacy_executions")) == (1, 0), row
            # R11 cancellation while a worker waits for a process: no leftover child.
            cancel_source = (
                'fn(work()) { r := run("sleep", "5"); return r.exit_code }\n'
                't := thread(work)\n'
                'sleep(50)\n'
                'cancel(t)\n'
                'try { print(t.join()) } catch(e) { print(e.code) }\n'
            )
            started = __import__("time").monotonic()
            proc, _ = run(cancel_source, imported=False)
            elapsed = __import__("time").monotonic() - started
            assert proc.returncode == 0 and proc.stdout == "runtime.cancelled\n" and proc.stderr == "", proc
            assert elapsed < 4, ("cancellation waited for the child", elapsed)

        returned = (
            f'fn(make_command()) {{ return cmd({launcher}, "child.py", "returned") }}\n'
            'fn(use_command(c)) { return c.run().stdout.trim() }\n'
            'print(use_command(make_command()))\n'
        )
        for imported in (True, False):
            (allowed / "launches").unlink(missing_ok=True)
            proc, row = run(returned, imported=imported)
            assert (proc.returncode, proc.stdout, proc.stderr) == (0, "returned\n", ""), (imported, proc)
            assert (row.get("vm_executions"), row.get("legacy_executions")) == (1, 0), row
            assert (allowed / "launches").read_text() == "child\n"
            (allowed / "launches").unlink(missing_ok=True)


        base["PATH"] = str(allowed) + os.pathsep + base["PATH"]
        if os.name == "nt":
            (allowed / "text-executable.cmd").write_text(
                '@echo accidental > shell-fallback\n', encoding="utf-8")
            proc, _ = run('run("text-executable.cmd")\n')
            assert proc.returncode == 1 and "expected a native Windows executable" in proc.stderr, proc
        else:
            bare = allowed / "text-executable"
            bare.write_text('echo accidental > shell-fallback\n', encoding="utf-8")
            bare.chmod(0o700)
            proc, _ = run('r := run("text-executable")\nprint(r.exit_code)\nprint(r.launched)\n')
            assert (proc.returncode, proc.stdout, proc.stderr) == (0, "126\nfalse\n", ""), proc
            assert not (allowed / "shell-fallback").exists()
            entry_text = (
                'r := run("text-executable")\n'
                'print(r.exit_code)\nprint(r.launched)\nprint(r.stdout == "")\nprint(r.stderr == "")\n'
            )
            for mode in ({}, {"NIFT_VM": "0"}):
                (allowed / "shell-fallback").unlink(missing_ok=True)
                proc, row = run(entry_text, imported=False, **mode)
                assert (proc.returncode, proc.stdout, proc.stderr) == (0, "0\ntrue\ntrue\ntrue\n", ""), (mode, proc)
                if not mode:
                    assert (row.get("vm_executions"), row.get("legacy_executions")) == (1, 0), row
                assert (allowed / "shell-fallback").read_text() == "accidental\n"
                (allowed / "shell-fallback").unlink()

            # A file that exists but is not executable is permission denied
            # (126, launched false), never command-not-found: filtering
            # unsearchable PATH directories must not turn this into 127.
            no_exec = allowed / "no-exec"
            no_exec.write_text("echo unexpected > no-exec-ran\n", encoding="utf-8")
            no_exec.chmod(0o600)
            for mode in ({}, {"NIFT_VM": "0"}):
                proc, row = run('r := run("no-exec")\nprint(r.exit_code)\nprint(r.launched)\n',
                                imported=False, **mode)
                assert (proc.returncode, proc.stdout, proc.stderr) == (0, "126\nfalse\n", ""), (mode, proc)
                if not mode:
                    assert row.get("vm_executions") == 1, row
            assert not (allowed / "no-exec-ran").exists()
            no_exec.unlink()
        assert not (allowed / "shell-fallback").exists()
        assert not (allowed / "launches").exists()

        # R2 handle lifetime: every Command value is a boxed counted handle, so
        # repeated construction in a loop, a session or through a caught unwind
        # must release the previous value under a deliberately small limit.
        handle_loop = (
            'i := 0\nwhile(i < 100) { c := cmd("true"); i += 1 }\nprint("ok")\n'
        )
        for imported in (True, False):
            proc, row = run(handle_loop, imported=imported, NIFT_HANDLE_LIMIT="8")
            assert (proc.returncode, proc.stdout, proc.stderr) == (0, "ok\n", ""), (imported, proc, row)
        handle_unwind = (
            'i := 0\nwhile(i < 100) {\n'
            '  c := cmd("true")\n'
            '  if(i == 50) { try { throw error("x") } catch(e) { } }\n'
            '  i += 1\n}\nprint("ok")\n'
        )
        proc, row = run(handle_unwind, imported=False, NIFT_HANDLE_LIMIT="8")
        assert (proc.returncode, proc.stdout, proc.stderr) == (0, "ok\n", ""), (proc, row)
        session_env = {**base, "NIFT_HANDLE_LIMIT": "4", "NIFT_VM": "require"}
        session_proc = subprocess.run([str(binary)], cwd=allowed, capture_output=True, text=True, timeout=45,
                                      input='i := 0\nwhile(i < 100) { c := cmd("true"); i += 1 }\nprint("ok")\n',
                                      env=session_env)
        assert (session_proc.returncode, session_proc.stdout, session_proc.stderr) == (0, "ok\n", ""), session_proc

        # Zero-argument run is an ordinary program error, never exit 70. The
        # public native spelling is refused before execution; both stay normal.
        for source in ('run()\n', 'native::run()\n'):
            proc, _ = run(source, imported=False)
            assert proc.returncode in (1, 2) and proc.returncode != 70, (source, proc)
            assert "internal failure" not in proc.stderr and "compiler defect" not in proc.stderr, (source, proc)
        # cmd()'s extra ProcessArg diagnostic register is initialized: an
        # invalid earlier operand refuses before the later operand runs.
        invalid_cmd = (
            'fn(later()) { print("late")\nreturn "x" }\n'
            'cmd("echo", [{"bad": true}], later())\n'
        )
        proc, _ = run(invalid_cmd, imported=False)
        assert proc.returncode == 1 and not proc.stdout and "cmd: arguments must be scalar" in proc.stderr, proc

        (allowed / "stream_writer.f").write_text(
            'struct(Box) {\n'
            'fn(save(path, value)) { h := ofstream(path); h.write_bytes(value); close(h) }\n'
            '}\nexport(Box)\n', encoding="utf-8")
        stream_case = 'import("./stream_writer.f")\nb := Box()\n'
        errors = []
        for mode in ({}, {"NIFT_VM": "0"}):
            proc, row = run(stream_case + 'b.save("binary", "wrong")\n', imported=False, **mode)
            assert proc.returncode == 1 and not proc.stdout and "write_bytes: expected bytes" in proc.stderr, proc
            assert (allowed / "binary").read_bytes() == b"", proc
            errors.append(proc.stderr)
            if not mode:
                assert (row.get("vm_executions"), row.get("legacy_executions")) == (1, 0), row
            proc, row = run(stream_case + 'b.save("binary", bytes([0, 127, 255]))\n', imported=False, **mode)
            assert (proc.returncode, proc.stdout, proc.stderr) == (0, "", ""), proc
            assert (allowed / "binary").read_bytes() == bytes([0, 127, 255])
            if not mode:
                assert (row.get("vm_executions"), row.get("legacy_executions")) == (1, 0), row
        assert errors[0] == errors[1], errors
    print("PASS package process execution and refusal controls")


if __name__ == "__main__":
    main()
