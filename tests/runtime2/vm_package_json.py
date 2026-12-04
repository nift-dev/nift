#!/usr/bin/env python3
"""Process-produced JSON injection through the default VM (R4 general inject).

The old package admission only admitted a guarded, literal-stdout-target
inject. Ordinary inject(path) now reads the produced file directly, so the
critical property here is that process-generated JSON still runs on the VM
with zero legacy executions, independent of the process success guard.
"""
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
    parser.add_argument("--mutant", action="store_true")
    opts = parser.parse_args()
    binary = opts.nift.resolve()
    if sys.platform == "win32":
        print("SKIP package process JSON shell fixture on Windows")
        return
    if opts.mutant:
        from sanctioned_mutant import build
        # Negative control: if the general inject read is broken, the ordinary
        # file-backed JSON case must fail instead of silently succeeding.
        edits = [("src/rt/natives/host_fs_read.cpp",
                  'Status host_inject_prepare(const Context& context, const Value* args, std::uint32_t argc, Value& out,\n'
                  '                           std::string& error) {',
                  'Status host_inject_prepare(const Context& context, const Value* args, std::uint32_t argc, Value& out,\n'
                  '                           std::string& error) {\n'
                  '    return fail(error, "inject: source is not readable");')]
        with tempfile.TemporaryDirectory(prefix="nift-package-json-mutant-") as scratch:
            root = Path(scratch)
            mutant = build(root / "object", edits=edits)
            (root / "data.json").write_text('{"v": 7}', encoding="utf-8")
            (root / "main.f").write_text('print(inject("data.json").v)\n', encoding="utf-8")
            proc = subprocess.run([str(mutant), "main.f"], cwd=root, capture_output=True, text=True, timeout=30)
            if proc.returncode == 0 or "inject: source is not readable" not in proc.stderr:
                raise SystemExit(f"inject read mutant lacked its expected verdict: {proc.stderr}")
        print("PASS package process JSON admission mutant")
        return
    with tempfile.TemporaryDirectory(prefix="nift-package-json-") as scratch:
        root = Path(scratch)
        fixture = root / "redis-cli"
        fixture.write_text(
            '#!/bin/sh\n'
            'printf "launch\\n" >> launches\n'
            'case "$2" in\n'
            '  good) printf \'[{"count":7,"text":"hello","ok":true}]\\n\' ;;\n'
            '  string) printf \'"hello"\' ;;\n'
            "  escape) printf '%s' '\"\\u00e9\"' ;;\n"
            "  del) printf '\"\\177\"' ;;\n"
            '  bad) printf \'{"unterminated":\' ;;\n'
            '  expression) printf \'"$[print(99)]"\' ;;\n'
            '  missing) rm -f -- "$3" ;;\n'
            "  large) awk 'BEGIN { printf \"[\"; for(i=0;i<5000;i++) "
            "printf \"%s{\\\"x\\\":7}\", (i?\",\":\"\"); print \"]\" }' ;;\n"
            'esac\n', encoding="utf-8")
        fixture.chmod(0o755)
        (root / "sqlite3").symlink_to(fixture.name)
        (root / "main.f").write_text('import("m.f")\nb := Box()\nb.read()\n', encoding="utf-8")
        base = {key: value for key, value in os.environ.items() if not key.startswith("NIFT_")}
        base["PATH"] = str(root) + os.pathsep + base["PATH"]

        def run(kind, inject="inject(temp)", guard=True, path="stdout.json", intervening="", backend="redis-cli", **env):
            (root / "launches").unlink(missing_ok=True)
            (root / "stats").unlink(missing_ok=True)
            option = "--json" if backend == "redis-cli" else "-json"
            body = 'if(result.exit_code != 0) { return null }\n' if guard else ""
            if backend == "sqlite3":
                body += 'if(open(temp).trim().empty()) { return null }\n'
            expected = {"string": '"hello"', "escape": '"u00e9"'}.get(
                kind, '[{"count":7,"text":"hello","ok":true}]')
            render = 'print(source)' if kind == "del" else f'print(source == {expected})'
            (root / "m.f").write_text(
                'struct(Box) {\nfn(open(path)) { return "" }\nfn(read()) {\n'
                f'temp := {json.dumps(path)}\n'
                f'result := cmd("{backend}", "{option}", "{kind}", temp).stdout(temp).run()\n'
                f'{body}{intervening}source := {inject}\n'
                f'{render}\nreturn null\n'
                '}\n}\nexport(Box)\n', encoding="utf-8")
            with (root / "trace").open("w") as trace:
                fd = trace.fileno()
                proc = subprocess.run(
                    [str(binary), "main.f"], cwd=root, capture_output=True, text=True, timeout=30,
                    env={**base, "NIFT_VM_STATS": "stats", "NIFT_TRACE_HOST": str(fd),
                         "NIFT_TRACE_HOST_VERSION": "2", **env}, pass_fds=(fd,))
            stats = root / "stats"
            counters = json.loads(stats.read_text().splitlines()[-1]) if stats.exists() else {}
            counters["inject_reads"] = sum(json.loads(line).get("op") == "inject"
                                            for line in (root / "trace").read_text().splitlines())
            return proc, counters

        positive = [
            (backend, inject, guard, mode, "")
            for backend in ("redis-cli", "sqlite3")
            for inject in ("inject(temp)", 'inject("stdout.json")')
            for guard in (True, False)
            for mode in ({}, {"NIFT_VM": "0"})
        ]
        positive.append(("redis-cli", "inject(temp)", True, {}, 'print("unexpected")\n'))
        for backend, inject, guard, mode, intervening in positive:
            result, stats = run("good", backend=backend, inject=inject, guard=guard,
                                intervening=intervening, **mode)
            expected = "unexpected\ntrue\n" if intervening else "true\n"
            assert result.returncode == 0 and not result.stderr, (result, stats)
            assert result.stdout == expected, (result, stats)
            assert (root / "launches").read_text() == "launch\n"
            if not mode:
                assert (stats["vm_executions"], stats["legacy_executions"], stats["inject_reads"]) == (1, 0, 1), stats
        for scalar, output in (("string", "true\n"), ("escape", "true\n"), ("del", "\x7f\n")):
            for mode in ({}, {"NIFT_VM": "0"}):
                result, stats = run(scalar, **mode)
                assert (result.returncode, result.stdout, result.stderr) == (0, output, ""), (result, stats)
        for kind, diagnostic in (("bad", "inject:"),
                                 ("expression", "inject: cannot evaluate injected expression"),
                                 ("missing", "inject: source is not readable")):
            result, stats = run(kind)
            assert result.returncode != 0 and not result.stdout and diagnostic in result.stderr, (result, stats)
            assert stats["legacy_executions"] == 0, stats
            assert (root / "launches").read_text() == "launch\n"
        result, stats = run("large", NIFT_VM_HEAP_BUDGET="150000")
        assert result.returncode != 0 and not result.stdout and "memory" in result.stderr.lower(), (result, stats)
        assert stats["legacy_executions"] == 0 and (root / "launches").read_text() == "launch\n"
        for literal in ('inject("other.json")', r'inject("stdout\.json")'):
            result, stats = run("good", inject=literal)
            assert result.returncode != 0 and "inject: source is not readable" in result.stderr, (
                literal, result, stats)
            assert not result.stdout and stats["legacy_executions"] == 0
        result, stats = run("good", path="../escaped.json", NIFT_FS_ROOT=str(root))
        assert result.returncode != 0 and "path escapes configured filesystem root" in result.stderr, (result, stats)
        assert not (root / "launches").exists()
    print("PASS package process JSON")


if __name__ == "__main__":
    main()
