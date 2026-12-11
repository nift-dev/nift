#!/usr/bin/env python3
"""Session schema/value name coexistence through the real REPL and typed REPL.

Legacy keeps a struct schema name and a value binding of the same spelling in
separate namespaces: reads resolve the binding, construction resolves the
schema. These witnesses pin both declaration orders, replacement, retained
instances, multiple schemas, and the intentional safety refusals around them.
"""
import argparse, json, os, re, subprocess, sys, tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from tty_session import run_tty

p = argparse.ArgumentParser()
p.add_argument('--nift', required=True)
p.add_argument('--out', type=Path, required=True)
a = p.parse_args()
binary = str(Path(a.nift).resolve())
a.out.parent.mkdir(parents=True, exist_ok=True)
records = []

positive = [
    ('struct-then-value-same-unit',
     'struct(P){v:=1};P:=5\nprint(P)\nprint(P+1)\n'
     'p:=P()\nprint(p.v)\nexit\n'),
    ('struct-then-value-lines',
     'struct(P){v:=7;fn(get()){return v}}\nP:=5\nprint(P)\n'
     'p:=P()\nprint(p.get())\nexit\n'),
    ('value-then-struct-lines',
     'P:=5\nstruct(P){v:=7;fn(get()){return v}}\nprint(P)\n'
     'p:=P()\nprint(p.get())\nexit\n'),
    ('value-writes-keep-schema',
     'struct(P){v:=1}\nP:=5\nP = 6\nprint(P)\nP += 1\nprint(P)\n'
     'p:=P()\nprint(p.v)\nexit\n'),
    ('replacement-keeps-value-and-retained-instance',
     'struct(P){v:=1;fn(get()){return v}}\nP:=5\np:=P()\n'
     'struct(P){v:=2;fn(get()){return v+10}}\n'
     'print(P)\nprint(p.get())\nq:=P()\nprint(q.get())\nexit\n'),
    ('multiple-schemas-with-values',
     'struct(P){v:=1};P:=5\nstruct(Q){v:=2};Q:=6\n'
     'p:=P();q:=Q()\nstruct(P){v:=10}\n'
     'print(P)\nprint(Q)\nprint(p.v)\nprint(q.v)\nr:=P()\nprint(r.v)\nexit\n'),
    ('instance-value-then-schema',
     'struct(Q){v:=7}\nP:=Q()\nprint(P.v)\nstruct(P){v:=1}\n'
     'print(P.v)\nr:=P()\nprint(r.v)\nexit\n'),
    ('schema-alias-keeps-old-instance-value',
     'struct(P){v:=1}\nP:=P()\nstruct(P){v:=2}\n'
     'print(P.v)\nr:=P()\nprint(r.v)\nexit\n'),
    ('constructor-all-expression-positions',
     'struct(P){v:=7}\nP:=5\nfn(makev()){return P()}\n'
     'z:=makev()\nprint(type(z))\nprint(type(P()))\n'
     'fn(idv(x)){return type(x)}\nprint(idv(P()))\n'
     'a:=[P()]\nprint(type(a[0]))\nq:=P()\nprint(type(q))\n'
     'fn(makearr()){return [P()]}\nprint(type(makearr()[0]))\nexit\n'),
    ('lambda-value-constructor-precedence',
     'struct(P){v:=7}\nP:=()=>9\nprint(type(P()))\n'
     'r:=P()\nprint(r.v)\nexit\n'),
    ('lambda-value-zero-arg-schema-construction',
     'struct(P){v:=7};P:=(x)=>x+1;p:=P();print(p.v)\nexit\n'),
    ('value-then-struct-same-unit',
     'P:=5;struct(P){v:=7;fn(get()){return v}};print(P);q:=P();print(q.get())\nexit\n'),
    ('binding-call-before-later-schema',
     'P:=(x)=>x+1;q:=P(2);struct(P){v:=7};print(q);r:=P();print(r.v)\nexit\n'),
    ('same-unit-schema-redefinition-retains-instances',
     'struct(P){v:=1};p:=P();q:=P();struct(P){v:=2}\n'
     'print(p.v);print(q.v);r:=P();print(r.v)\nexit\n'),
    # R8: the schema registration persists across inputs.
    ('schema-retained-across-inputs',
     'struct(P){v:=7;fn(get()){return v}}\n'
     'p:=P()\n'
     'print(p.get())\nexit\n'),
    # DX1: the conventional `fn name(args)` spelling is accepted in session
    # inputs and shares the canonical compiler/execution machinery.
    ('dx1-conventional-function-syntax',
     'fn add(a,b){return a+b}\n'
     'print(add(2,3))\n'
     'fn(fact(n)){if(n<2){return 1}return n*fact(n-1)}\n'
     'print(fact(5))\nexit\n'),
    # R8: instances from before and after a redefinition keep their method
    # version through a factory, a parameter and a retained closure.
    ('schema-version-methods-across-inputs',
     'struct(P){v:=1;fn(show()){return "one"}}\n'
     'fn(make()){return P()}\n'
     'p1:=P()\n'
     'struct(P){v:=2;fn(show()){return "two"}}\n'
     'p2:=make()\n'
     'print(p1.v);print(p1.show());print(p2.v);print(p2.show())\n'
     'fn(showit(p)){return p.show()}\n'
     'print(showit(p1));print(showit(p2))\n'
     'fn(keep(p)){return ()=>p.show()}\n'
     'ca:=keep(p1)\n'
     'cb:=keep(p2)\n'
     'print(ca());print(cb())\nexit\n'),
]
for name, source in positive:
    baseline = None
    for mode in ['0', '1', 'require']:
        with tempfile.TemporaryDirectory(prefix='cp19-namespaces-') as td:
            stats = Path(td) / 'stats'
            env = {k: v for k, v in os.environ.items() if not k.startswith('NIFT_')}
            env.update(HOME=td, NIFT_VM=mode, NIFT_VM_STATS=str(stats), NO_COLOR='1')
            r = subprocess.run([binary, '-i'], input=source, cwd=td, env=env,
                               text=True, capture_output=True, timeout=30)
            rows = [json.loads(x) for x in stats.read_text().splitlines()] if stats.exists() else []
            row = dict(case=name, mode=mode, status=r.returncode, stdout=r.stdout,
                       stderr=r.stderr, stats=rows, source=source)
            records.append(row)
            a.out.write_text(json.dumps(records, indent=2) + '\n')
            if baseline is None:
                baseline = (r.returncode, r.stdout, r.stderr)
                assert r.returncode == 0 and not r.stderr, row
                continue
            assert (r.returncode, r.stdout, r.stderr) == baseline, row
            assert len(rows) == source.count('\n') - 1, row
            assert all(x['outcome'] == 'vm' and x['vm_executions'] == 1 and
                       x['legacy_executions'] == 0 for x in rows), row

# R8-B: a schema call with arguments and no constructor is legacy's
# constructor-arity error at the call. The lambda value with the same name is
# not called and no argument is evaluated (SIDE must not print); the VM executes
# the error at the same point as legacy.
runtime_errors = [
    ('lambda-value-constructor-arity',
     ['struct(P){v:=7}', 'P:=(x)=>x+1', 'fn(side(x)){print("SIDE");return x}',
      'P(side(2))', 'exit'], 'struct constructor argument count mismatch: P'),
    ('failed-new-schema-not-published',
     ['x:=1/0; struct(P){v:=7}', 'p:=P()', 'exit'], 'undefined callable: P'),
    ('failed-redefinition-keeps-old-schema',
     ['struct(P){v:=1}', 'x:=1/0; struct(P){v:=2}', 'p:=P()', 'print(p.v)', 'exit'], None),
]
for name, lines, reason in runtime_errors:
    source = '\n'.join(lines) + '\n'
    baseline = None
    for mode in ['0', '1', 'require']:
        with tempfile.TemporaryDirectory(prefix='cp19-namespaces-err-') as td:
            stats = Path(td) / 'stats'
            env = {k: v for k, v in os.environ.items() if not k.startswith('NIFT_')}
            env.update(HOME=td, NIFT_VM=mode, NIFT_VM_STATS=str(stats), NO_COLOR='1')
            r = subprocess.run([binary, '-i'], input=source, cwd=td, env=env,
                               text=True, capture_output=True, timeout=30)
            rows = [json.loads(x) for x in stats.read_text().splitlines()] if stats.exists() else []
            row = dict(case=name, mode=mode, status=r.returncode, stdout=r.stdout,
                       stderr=r.stderr, stats=rows, source=source)
            records.append(row)
            a.out.write_text(json.dumps(records, indent=2) + '\n')
            assert r.returncode == 0 and 'SIDE' not in r.stdout, row
            if reason is not None:
                assert reason in r.stderr, row
            channels = (r.returncode, r.stdout, r.stderr)
            if baseline is None:
                baseline = channels
                continue
            assert channels == baseline, row
            if reason is not None:
                assert rows[-1]['outcome'] == 'vm-error', row
            if name == 'failed-redefinition-keeps-old-schema':
                assert r.stdout == '1\n' or r.stdout.endswith('1\n'), row
            assert all(x['outcome'] in ('vm', 'vm-error') for x in rows), row
            assert all(x['legacy_executions'] == 0 for x in rows), row

# R8 lifetime: schema versions with no live instances must not pin their
# compiled Programs. After 60 redefinitions (and no retained instances) the
# session retires all but the current unit.
stress = '\n'.join(['struct(P){v:=%d}' % i for i in range(1, 61)] + ['print(1)', 'exit']) + '\n'
for mode in ['1', 'require']:
    with tempfile.TemporaryDirectory(prefix='cp19-namespaces-lifetime-') as td:
        stats = Path(td) / 'stats'
        env = {k: v for k, v in os.environ.items() if not k.startswith('NIFT_')}
        env.update(HOME=td, NIFT_VM=mode, NIFT_VM_STATS=str(stats), NO_COLOR='1')
        r = subprocess.run([binary, '-i'], input=stress, cwd=td, env=env, text=True, capture_output=True,
                           timeout=30)
        rows = [json.loads(x) for x in stats.read_text().splitlines()] if stats.exists() else []
        row = dict(case='schema-lifetime-reclamation', mode=mode, status=r.returncode, stdout=r.stdout,
                   stderr=r.stderr, stats=rows, source=stress)
        records.append(row)
        a.out.write_text(json.dumps(records, indent=2) + '\n')
        assert r.returncode == 0 and r.stdout.endswith('1\n'), row
        assert rows and rows[-1]['outcome'] == 'vm' and rows[-1]['legacy_executions'] == 0, row
        assert rows[-1]['retained_code_units'] <= 8, row
        assert rows[-1]['code_slots'] <= 16, row

# R8 review integration regressions: atom remapping in isolate/async field
# reads, and a task-returned old schema version surviving a redefinition.
vm_scripts = [
    ('r8-async-dynamic-field', (
        'struct(S){f:=100}\nstruct(P){sharedfield:=1}\nstruct(Q){sharedfield:=2}\n'
        'fn(reader(x)){return x.sharedfield}\nfn(go(p,q)){return reader(p)+reader(q)}\n'
        'p:=P();q:=Q()\nt:=thread(go,p,q)\nprint(t.join())\n'), '3\n', ''),
    ('r8-transferred-old-version', (
        'struct(P){v:=1;fn(show()){return "one"}}\n'
        'fn[async](mk()){p:=P();return p}\nq:=await mk()\n'
        'struct(P){v:=2;fn(show()){return "two"}}\nprint(q.show())\n'), 'one\n', ''),
    ('r8-late-task-old-version', (
        'struct(P){v:=1;fn(show()){return "one"}}\n'
        'fn[async](mk()){sleep(200);p:=P();return p}\n'
        'f:=mk()\nstruct(P){v:=2;fn(show()){return "two"}}\n'
        'q:=await f\nprint(q.show())\n'), 'one\n', ''),
    ('r8-completed-task-old-version', (
        'struct(P){v:=1;fn(show()){return "one"}}\n'
        'fn[async](mk()){p:=P();return p}\nf:=mk()\nsleep(300)\n'
        'struct(P){v:=2;fn(show()){return "two"}}\n'
        'q:=await f\nprint(q.show())\n'), 'one\n', ''),
]
for name, body, want_out, want_err in vm_scripts:
    with tempfile.TemporaryDirectory(prefix='cp19-namespaces-vm-') as td:
        path = Path(td) / 'main.f'
        path.write_text(body)
        stats = Path(td) / 'stats'
        env = {k: v for k, v in os.environ.items() if not k.startswith('NIFT_')}
        env.update(HOME=td, NIFT_VM='require', NIFT_VM_STATS=str(stats), NO_COLOR='1')
        r = subprocess.run([binary, 'main.f'], cwd=td, env=env, text=True, capture_output=True, timeout=30)
        rows = [json.loads(x) for x in stats.read_text().splitlines()] if stats.exists() else []
        row = dict(case=name, mode='require', status=r.returncode, stdout=r.stdout, stderr=r.stderr,
                   stats=rows, source=body)
        records.append(row)
        a.out.write_text(json.dumps(records, indent=2) + '\n')
        assert r.returncode == 0 and r.stdout == want_out and want_err in r.stderr, row
        assert rows and rows[-1]['outcome'] == 'vm' and rows[-1]['legacy_executions'] == 0, row

negative = [
    ('struct-vs-function',
     'struct(P){v:=1}\n', 'fn(P()){return 2}\n', 'session:struct-name-conflict'),
    ('function-vs-struct',
     'fn(P()){return 2}\n', 'struct(P){v:=1}\n', 'session:struct-name-conflict'),
    ('struct-dynamic-shadow',
     'v:=99\n', 'struct(Point){v:=1;fn(get()){return v}}\n', 'session:struct-dynamic-shadow'),
    ('fn-vs-value-redeclared',
     'x:=5\n', 'fn(x()){return 1}\n', 'session:redeclared'),
]
for name, seed, statement, reason in negative:
    source = seed + statement + 'print("FORBIDDEN")\nexit\n'
    for mode in ['1', 'require']:
        with tempfile.TemporaryDirectory(prefix='cp19-namespaces-neg-') as td:
            stats = Path(td) / 'stats'
            env = {k: v for k, v in os.environ.items() if not k.startswith('NIFT_')}
            env.update(HOME=td, NIFT_VM=mode, NIFT_VM_STATS=str(stats), NO_COLOR='1')
            r = subprocess.run([binary, '-i'], input=source, cwd=td, env=env,
                               text=True, capture_output=True, timeout=30)
            rows = [json.loads(x) for x in stats.read_text().splitlines()] if stats.exists() else []
            row = dict(case=name, mode=mode, status=r.returncode, stdout=r.stdout,
                       stderr=r.stderr, stats=rows, source=source)
            records.append(row)
            a.out.write_text(json.dumps(records, indent=2) + '\n')
            assert r.returncode == 1 and 'FORBIDDEN' not in r.stdout, row
            assert rows and rows[-1]['reason'] == reason, row
            assert rows[-1]['vm_executions'] == 0 and rows[-1]['legacy_executions'] == 0, row
            assert all(x['vm_executions'] == 1 and x['legacy_executions'] == 0
                       for x in rows[:-1]), row

# The refusal leaves the coexistence state untouched: the same value reads 5,
# the schema still constructs, and the retained instance still uses its own
# schema version after the refused function declaration.
seed = ['struct(P){v:=7;fn(get()){return v}}', 'P:=5', 'p:=P()']
lines = seed + [
    'print("BEFORE")',
    'fn(P()){return 2}',
    'print(P)',
    'q:=P()',
    'print(q.get())',
    'print(p.get())',
    'struct(P){v:=9;fn(get()){return v+10}}',
    'print(P)',
    'print(p.get())',
    'r:=P()',
    'print(r.get())',
    'exit',
]
with tempfile.TemporaryDirectory(prefix='cp19-namespaces-tty-') as td:
    env = {k: v for k, v in os.environ.items() if not k.startswith('NIFT_')}
    env.update(HOME=td, NO_COLOR='1')
    status, output = run_tty([binary, '-i'], td, env, lines)
    row = dict(case='refusal-state-preservation', mode='tty', status=status,
               stdout=output, stderr='', stats=[], lines=lines)
    records.append(row)
    a.out.write_text(json.dumps(records, indent=2) + '\n')
    assert status == 0, row
    assert 'FORBIDDEN' not in output, row
    assert re.search(r'NIFT_VM session refused: session:struct-name-conflict:', output), row
    tail = output.split('BEFORE\n', 1)
    assert len(tail) == 2, row
    assert tail[1].endswith('5\n7\n7\n5\n7\n19\n'), row

print(f'PASS session schema/value namespaces: {len(records)} observations; '
      'both orders, precedence, replacement, retained instances, refusals')
