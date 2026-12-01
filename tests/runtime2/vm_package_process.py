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
            (allowed / "launches").unlink()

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
            (allowed / "launches").unlink()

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

        for source, reason in (
            ('print("before")\nprogram := "echo"\nr := run(program, "hi")\n', "callable:run"),
            (f'print("before")\nc := cmd({launcher}, "child.py")\nc.run()\n', "callable:cmd"),
        ):
            for imported in (True, False):
                proc, row = run(source, imported=imported)
                assert proc.returncode == 1 and not proc.stdout and f"({reason})" in proc.stderr, proc
                assert (row.get("vm_executions"), row.get("legacy_executions")) == (0, 0), row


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
        assert not (allowed / "shell-fallback").exists()
        assert not (allowed / "launches").exists()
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
