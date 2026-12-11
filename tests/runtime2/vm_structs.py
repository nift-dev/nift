#!/usr/bin/env python3
"""CP12 phase B: structs on the VM (rt/structs.h, compiler_structs.cpp)
against legacy.

  vm_structs.py --nift ./nift [--jobs 2] [--table] [--gen N --seed S]

Programs: the legacy struct probes (tests/runtime2/semantics-structs) and
the shapes below (fields, methods, implicit members and `this`,
constructors, private members, binding-type errors, method calls from
loops and functions, instances held by globals). Each runs on legacy and on
NIFT_VM=1: the results must be identical or match a CP12 policy
(vm_policies.py), and the outcome is pinned (`vm`, or the refusal reason).
--gen adds random struct programs (agreement with legacy only).
"""
import argparse
import concurrent.futures as cf
import json
import os
import random
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import vm_policies  # noqa: E402

COUNTER = 'struct (Counter) {\n  n := 0\n  step := 1\n  fn(Counter(s)) {\n    step = s\n  }\n' \
          '  fn(next()) {\n    n = n + step\n    return n\n  }\n  fn(twice()) {\n    next()\n    return this.next()\n  }\n}\n'
CONTEXTS = {
    "top": "{decl}c := Counter(2)\n{use}\n",
    "loop": "{decl}c := Counter(2)\ni0 := 0\nwhile (i0 < 2) {{\n  i0 += 1\n  {use}\n}}\n",
    "fn": "{decl}fn(w0()) {{\n  c := Counter(2)\n  {use}\n  return 0\n}}\nprint(w0())\n",
    "fnloop": "{decl}fn(w0()) {{\n  c := Counter(2)\n  {use}\n  return 0\n}}\ni0 := 0\nwhile (i0 < 2) {{\n  i0 += 1\n"
              "  print(w0())\n}}\n",
    "global": "{decl}c := Counter(2)\nfn(w0()) {{\n  {use}\n  return 0\n}}\nprint(w0())\nprint(w0())\n",
}
USES = {
    "method": ("print(c.next())", {"*": "vm"}),
    "nested-method": ("print(c.twice())", {"*": "vm"}),
    # Legacy fails on field access in loop code (L42): refused there.
    "field-read": ("print(c.n + c.step)", {"*": "vm", "loop": "context:struct-field", "fnloop": "context:struct-field"}),
    "field-write": ("c.n = c.n + 10\n  print(c.next())",
                    {"*": "vm", "loop": "context:struct-field", "fnloop": "context:struct-field"}),
    "field-type-error": ('c.n = "s"', {"*": "vm", "loop": "context:struct-field", "fnloop": "context:struct-field"}),
    # D-NEXT-refsem #4: an instance is a reference on the VM too (legacy
    # shares it), so the copy runs (it was refused as aliasing before).
    "copy": ("d := c\n  print(1)", {"*": "vm"}),
    # CP25-R: print no longer refuses by kind; D-NEXT-refsem #4 made an
    # instance a first-class value (it was refused as struct-value before).
    "print": ("print(c)", {"*": "vm"}),
}

SHAPES = {
    "double-field": ('struct (P) {\n  x := 1.5\n}\np := P()\np.x = 2\nprint(p.x)\np.x += 1\nprint(p.x)\n', "vm"),
    "string-field": ('struct (P) {\n  s := "a"\n  fn(add(t)) {\n    s += t\n    return s\n  }\n}\np := P()\n'
                     'print(p.add("b"))\nprint(p.add("c"))\n', "vm"),
    "this-shadow": ('struct (P) {\n  x := 1\n  fn(set(x)) {\n    this.x = x\n    return this.x\n  }\n}\np := P()\n'
                    'print(p.set(4))\nprint(p.x)\n', "vm"),
    "ctor-arity": ('struct (P) {\n  x := 1\n}\np := P(3)\n', "vm"),
    "ctor-arity-suppresses-args": ('struct (P) {\n  x := 1\n}\nfn(side()) { print("SIDE"); return 3 }\n'
                                   'p := P(side())\n', "vm"),
    "ctor-arity-zero-arg": ('struct (P) {\n  x := 7\n}\np := P()\nprint(p.x)\n', "vm"),
    "value-then-struct-same-unit": ('P := 5\nstruct(P) { v := 1 }\nq := P()\nprint(P)\nprint(q.v)\n', "vm"),
    # The declaration is admitted; the direct constructor-member chain keeps
    # the pre-existing kind-inference refusal (both engines reject the chain).
    "value-then-struct-direct-member": ('P := 5\nstruct(P) { v := 1 }\nq := P()\nprint(P)\nprint(P().v)\n',
                                       "type:member"),
    "statement-before-struct": ('x := 1\ny := x + 1\nprint(y)\nstruct(P) { v := 1 }\np := P()\nprint(p.v)\n', "vm"),
    "computed-binding-before-struct": ('x := 1\nf := (v) => v + 1\ny := f(x)\nstruct(P) { v := 1 }\n'
                                       'p := P()\nprint(p.v + y)\n', "vm"),
    "function-called-after-struct": ('fn(make()) { return P() }\nstruct(P) { v := 1 }\np := make()\n'
                                     'print(p.v)\n', "vm"),
    # R8: a construction before the declaration executes raises legacy's
    # undefined callable at run time (no whole-program use-order refusal).
    "earlier-construction-direct": ('p := P()\nstruct(P) { v := 1 }\n', "vm"),
    "function-called-before-struct": ('fn(make()) { return P() }\nx := make()\nstruct(P) { v := 1 }\n', "vm"),
    "function-return-before-struct": ('fn(make()) { return P() }\nf := make\nf()\nstruct(P) { v := 1 }\n', "vm"),
    "lambda-called-after-struct": ('f := () => P()\nstruct(P) { v := 1 }\np := f()\nprint(p.v)\n', "vm"),
    "lambda-called-before-struct": ('f := () => P()\nf()\nstruct(P) { v := 1 }\n', "vm"),
    "lambda-passed-before-struct": ('a := [1]\na.map(x => P())\nstruct(P) { v := 1 }\n', "vm"),
    "object-field-callable-before-struct": ('o := {"cb": () => P()}\no.cb()\nstruct(P) { v := 1 }\n', "vm"),
    "struct-method-before-struct": ('struct(S) { fn(make()) { return P() } }\nx := S()\nx.make()\n'
                                    'struct(P) { v := 1 }\n', "vm"),
    "other-constructor-before-struct": ('struct(S) { fn(S()) { return P() } }\nx := S()\n'
                                        'struct(P) { v := 1 }\n', "vm"),
    "loop-construct-before-struct": ('i := 0\nwhile(i < 1) { p := P(); i += 1 }\nstruct(P) { v := 1 }\n',
                                     "vm"),
    "loop-unrelated-before-struct": ('i := 0\nwhile(i < 1) { i += 1 }\nstruct(P) { v := 1 }\n'
                                     'p := P()\nprint(p.v)\n', "vm"),
    # Dead code is not an earlier construction: execution order decides.
    "dead-branch-construction": ('if (false) { p := P() }\nstruct(P) { v := 1 }\n'
                                 'p := P()\nprint(p.v)\n', "vm"),
    "unreachable-construction": ('fn(f()) { return 1; q := P() }\nprint(f())\n'
                                 'struct(P) { v := 1 }\n', "vm"),
    "zero-iteration-loop-construction": ('i := 0\nwhile(i < 0) { p := P(); i += 1 }\n'
                                         'struct(P) { v := 1 }\np := P()\nprint(p.v)\n', "vm"),
    "uncalled-lambda": ('f := () => P()\nstruct(P) { v := 1 }\np := P()\nprint(p.v)\n', "vm"),
    "scope-shadowed-name": ('fn(f(P)) { return P }\nP := 5\nstruct(P) { v := 1 }\n'
                            'p := P()\nprint(p.v)\nprint(f(3))\n', "vm"),
    # R8-B: a schema wins over a same-name lambda binding in every position.
    "script-lambda-binding-zero-arg": ('struct(P) { v := 7 }\nP := (x) => x + 1\n'
                                       'p := P()\nprint(p.v)\n', "vm"),
    "script-lambda-binding-arity": ('struct(P) { v := 7 }\nP := (x) => x + 1\nP(2)\n', "vm"),
    "script-lambda-binding-arity-side": ('struct(P) { v := 7 }\nP := (x) => x + 1\n'
                                         'fn(side(x)) { print("SIDE"); return x }\nP(side(2))\n', "vm"),
    "binding-before-struct-value-call": ('P := (x) => x + 1\nq := P(2)\nstruct(P) { v := 7 }\n'
                                         'print(q)\nr := P()\nprint(r.v)\n', "vm"),
    "same-unit-redefinition-retains": ('struct(P) { v := 1 }\np := P()\nstruct(P) { v := 2 }\n'
                                       'q := P()\nprint(p.v)\nprint(q.v)\n', "vm"),
    "ctor-arity-wrong-count": ('struct(P) { v := 7\n fn(P(x)) { v = x } }\nq := P()\n', "vm"),
    # R8: an instance created after a redefinition must execute the method of
    # its own descriptor version when it flows through a function, a lambda or
    # a parameter (the rejected v2 experiment dispatched the first schema).
    "redefinition-method-function-flow": (
        'struct(P) { v := 1\n  fn(show()) { return "one" }\n}\n'
        'fn(make()) { return P() }\n'
        'struct(P) { v := 2\n  fn(show()) { return "two" }\n}\n'
        'a := make()\nprint(a.v)\nprint(a.show())\n', "vm"),
    "redefinition-method-lambda-flow": (
        'struct(P) { v := 1\n  fn(show()) { return "one" }\n}\n'
        'f := () => P()\n'
        'struct(P) { v := 2\n  fn(show()) { return "two" }\n}\n'
        'a := f()\nprint(a.v)\nprint(a.show())\n', "vm"),
    "redefinition-method-parameter-flow": (
        'struct(P) { v := 1\n  fn(show()) { return "one" }\n}\n'
        'p1 := P()\n'
        'struct(P) { v := 2\n  fn(show()) { return "two" }\n}\n'
        'p2 := P()\nfn(showit(p)) { return p.show() }\n'
        'print(showit(p1))\nprint(showit(p2))\n', "vm"),
    "redefinition-method-closure-retained": (
        'struct(P) { v := 1\n  fn(show()) { return "one" }\n}\n'
        'a := P()\n'
        'struct(P) { v := 2\n  fn(show()) { return "two" }\n}\n'
        'b := P()\nfn(keep(p)) { return () => p.show() }\n'
        'fa := keep(a)\nfb := keep(b)\nprint(fa())\nprint(fb())\n', "vm"),
    "redefinition-method-nested-this": (
        'struct(P) { v := 1\n  fn(show()) { return "one" }\n'
        '  fn(twice()) { return this.show() + "!" }\n}\n'
        'fn(make()) { return P() }\n'
        'struct(P) { v := 2\n  fn(show()) { return "two" }\n'
        '  fn(twice()) { return this.show() + "!" }\n}\n'
        'a := make()\nprint(a.twice())\n', "vm"),
    "redefinition-method-field-layout": (
        'struct(P) { a := 1\n  fn(get()) { return a }\n}\n'
        'fn(make()) { return P() }\n'
        'struct(P) { b := 2\n  fn(get()) { return b }\n}\n'
        'p1 := P()\nq := make()\nprint(p1.get())\nprint(q.get())\n', "vm"),
    # The receiver version's own arity decides; no argument is evaluated.
    "redefinition-method-arity-error": (
        'struct(P) { v := 1\n  fn(show(x)) { print("SIDE"); return "one:" + x }\n}\n'
        'fn(make()) { return P() }\n'
        'struct(P) { v := 2\n  fn(show()) { return "two" }\n}\n'
        'a := make()\nprint(a.show())\n', "vm"),
    # A method in the first schema and not the second is still missing on the
    # redefined instance; a method only in the second is found.
    "redefinition-method-missing": (
        'struct(P) { v := 1\n  fn(show()) { return "one" }\n}\n'
        'fn(make()) { return P() }\n'
        'struct(P) { v := 2\n  fn(other()) { return "two" }\n}\n'
        'a := make()\nprint(a.show())\n', "vm"),
    "redefinition-method-added": (
        'struct(P) { v := 1\n  fn(other()) { return "one" }\n}\n'
        'fn(make()) { return P() }\n'
        'struct(P) { v := 2\n  fn(show()) { return "two" }\n}\n'
        'a := make()\nprint(a.show())\n', "vm"),
    # R8 review: dynamic field access keeps descriptor privacy; a private
    # method remains callable from another method of the same schema name.
    "redefinition-dynamic-private-field": (
        'struct(P) { private n := 1 }\nstruct(Q) { private n := 2 }\n'
        'fn(reader(x)) { return x.n }\np := P()\nq := Q()\n'
        'print(reader(p))\nprint(reader(q))\n', "vm"),
    "redefinition-private-method-union": (
        'struct(P) { private fn(secret()) { return 1 }\n'
        '  fn(call(q)) { return q.secret() } }\n'
        'struct(Q) { private fn(secret()) { return 2 } }\n'
        'p := P()\nq := Q()\nprint(p.call(p))\nprint(p.call(q))\n', "vm"),
    "redefinition-private-method-call": (
        'struct(P) { private fn(secret()) { return 9 }\n'
        '  fn(call(q)) { return q.secret() } }\np1 := P()\n'
        'struct(P) { private fn(secret()) { return 8 }\n'
        '  fn(call(q)) { return q.secret() } }\np2 := P()\n'
        'print(p2.call(p2))\n', "vm"),
    # R8 review: an unregistered constructor raises before any argument runs.
    "redefinition-undefined-constructor-args": (
        'fn(side()) { print("SIDE"); return 1 }\n'
        'q := P(side())\nstruct(P) { v := 7 }\n', "vm"),
    # R8 review: a missing field through a later-version instance reports at the
    # return with legacy's prefix.
    "redefinition-field-layout-return": (
        'struct(P) { a := 1 }\nfn(make()) { return P() }\n'
        'struct(P) { b := 2 }\nfn(f(q)) { return q.a }\na := make()\n'
        'print(f(a))\n', "vm"),
    "private-field": ('struct (C) {\n  private n := 0\n  fn(next()) {\n    n = n + 1\n    return n\n  }\n}\n'
                      'c := C()\nprint(c.next())\nprint(c.next())\n', "vm"),
    "private-read": ('struct (C) {\n  private n := 0\n}\nc := C()\nprint(c.n)\n', "struct-private"),
    "private-method": ('struct (C) {\n  private fn(hid()) {\n    return 5\n  }\n  fn(pub()) {\n    return hid() + 1\n  }\n}\n'
                       'c := C()\nprint(c.pub())\n', "vm"),
    "no-field": ('struct (P) {\n  x := 1\n}\np := P()\nprint(p.zz)\n', "struct-no-field"),
    "two-instances": ('struct (P) {\n  x := 0\n  fn(inc()) {\n    x++\n    return x\n  }\n}\na := P()\nb := P()\n'
                      'print(a.inc())\nprint(a.inc())\nprint(b.inc())\nprint(a.x)\nprint(b.x)\n', "vm"),
    "method-loop-inside": ('struct (P) {\n  x := 1\n  fn(get()) {\n    i := 0\n    while (i < 2) {\n      i += 1\n'
                           '      x = x + 1\n    }\n    return x\n  }\n}\np := P()\nprint(p.get())\n',
                           "context:struct-field"),
    "method-calls-fn": ('fn(sq(v)) {\n  return v * v\n}\nstruct (P) {\n  x := 3\n  fn(area()) {\n    return sq(x)\n  }\n}\n'
                        'p := P()\nprint(p.area())\n', "vm"),
    "index-error-in-method": ('struct (P) {\n  x := 0\n  fn(at(k)) {\n    a := [1, 2]\n    return a[k]\n  }\n}\n'
                              'p := P()\nprint(p.at(1))\nprint(p.at(7))\n', "vm"),
}

# The legacy probes (directory -> outcome on the VM, or the refusal reason).
PROBES = {
    "basic": "vm", "concat": "type:+", "constructor": "vm",
    # D-NEXT-refsem #4: element_member_assign was struct-construction, equality
    # and reference were aliasing, type was struct-value (instances are values).
    "element_member_assign": "struct-value", "equality": "vm",
    "field_init_time": "struct-field-init", "field_type": "vm", "loop": "vm", "method_arity": "static-error:arity",
    "method_free_caller": "free-name", "method_free_global": "free-name",
    "method_on_call": "opaque:legacy-runtime-error", "nested": "struct-field-init", "new_field": "struct-no-field",
    "no_field": "struct-no-field", "print": "struct-field-init", "private_field": "struct-private",
    "private_method": "struct-private", "redeclared": "type:member", "reference": "vm",
    "self_call": "vm", "shadows_fn": "struct-shadows-fn", "stringify": "struct-field-init",
    "this_assign": "assign-free-name", "this_outside": "free-name", "type": "vm",
}


def run(nift, d, env):
    p = subprocess.run([os.environ.get("NIFT_TEST_TIMEOUT", "timeout"), "30", nift, "main.f"], cwd=d, capture_output=True,
                       env=dict({"PATH": os.environ.get("PATH", "/usr/bin:/bin"), "HOME": d, "LANG": "C"}, **env))
    stats = os.path.join(d, "stats.jsonl")
    st = json.loads(open(stats).read().splitlines()[-1]) if os.path.exists(stats) else {}
    if os.path.exists(stats):
        os.remove(stats)
    return p.returncode, p.stdout, p.stderr, st


def check(args, work, item):
    name, src, want = item
    d = tempfile.mkdtemp(dir=work)
    if os.path.isdir(src):
        shutil.copytree(src, d, dirs_exist_ok=True)
    else:
        with open(os.path.join(d, "main.f"), "w") as f:
            f.write(src)
    a = run(args.nift, d, {"NIFT_VM": "0"})  # legacy oracle: explicit (VM-default policy)
    b = run(args.nift, d, {"NIFT_VM": "1", "NIFT_VM_STATS": os.path.join(d, "stats.jsonl")})
    source = open(os.path.join(d, "main.f"), "rb").read()
    verdict, policy = vm_policies.classify((a[1], a[2], a[0]), (b[1], b[2], b[0]), b[3], source)
    outcome = b[3].get("outcome")
    label = "vm" if outcome in ("vm", "vm-error") else (b[3].get("reason") or outcome)
    problems = [] if verdict in ("same", "approved") else [f"legacy {a[:3]!r} != vm {b[:3]!r}"]
    if not args.table and want is not None and label != want:
        problems.append(f"expected {want}, got {label}")
    return name, label if verdict != "approved" else f"{label} ({policy})", problems, source.decode()


def random_struct(seed, index):
    rng = random.Random(seed * 31337 + index)
    fields = [(f"f{k}", rng.choice(["0", "1", "2.5", '"s"', "true"])) for k in range(rng.randint(1, 3))]
    nums = [n for n, v in fields if v in ("0", "1", "2.5")]
    strs = [n for n, v in fields if v == '"s"']
    lines = ["struct (S) {"] + [f"  {n} := {v}" for n, v in fields]
    methods = []
    for m in range(rng.randint(1, 3)):
        body = []
        for _ in range(rng.randint(1, 3)):
            opts = []
            if nums:
                n = rng.choice(nums)
                opts += [f"{n} = {n} + a", f"this.{n} += 1", f"{n} *= 2"]
            if strs:
                opts.append(f'{rng.choice(strs)} += "x"')
            if m > 0:
                opts.append(f"m{rng.randrange(m)}(1)")
            if rng.random() < 0.05:
                opts.append(f'{rng.choice([n for n, v in fields])} = [1]')
            body.append(rng.choice(opts) if opts else "q := 1")
        ret = rng.choice([n for n, v in fields])
        methods.append(f"m{m}")
        lines.append(f"  fn(m{m}(a)) {{\n    " + "\n    ".join(body) + f"\n    return {ret}\n  }}")
    lines.append("}")
    main = ["s := S()"]
    for _ in range(rng.randint(1, 4)):
        call = f"print(s.{rng.choice(methods)}({rng.randint(0, 3)}))"
        r = rng.random()
        if r < 0.3:
            call = "i0 = 0\nwhile (i0 < 2) {\n  i0 += 1\n  " + call + "\n}"
        elif r < 0.45 and nums:
            n = rng.choice(nums)
            call = f"s.{n} = s.{n} + 1\nprint(s.{n})"
        main.append(call)
    main.insert(1, "i0 := 0")
    return "\n".join(lines + main) + "\n"


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--nift", required=True)
    ap.add_argument("--jobs", type=int, default=2)
    ap.add_argument("--table", action="store_true")
    ap.add_argument("--gen", type=int, default=0)
    ap.add_argument("--seed", type=int, default=1)
    args = ap.parse_args()
    args.nift = os.path.abspath(args.nift)
    items = []
    for use, (code, wants) in USES.items():
        for ctx, tmpl in CONTEXTS.items():
            items.append((f"{use}-{ctx}", tmpl.format(decl=COUNTER, use=code), wants.get(ctx, wants["*"])))
    items += [(n, src, want) for n, (src, want) in SHAPES.items()]
    probes = os.path.join(HERE, "semantics-structs")
    for d in sorted(os.listdir(probes)):
        if os.path.isdir(os.path.join(probes, d, "p")):
            items.append((f"probe:{d}", os.path.join(probes, d, "p"), PROBES.get(d)))
    items += [(f"random #{i}", random_struct(args.seed, i), None) for i in range(args.gen)]
    failures, tally = 0, {}
    with tempfile.TemporaryDirectory(prefix="vm-structs-") as work:
        with cf.ThreadPoolExecutor(args.jobs) as pool:
            for name, label, problems, src in pool.map(lambda it: check(args, work, it), items):
                tally[label] = tally.get(label, 0) + 1
                if args.table:
                    print(f"{name:32} {label}{'  DIFF' if problems else ''}")
                if problems:
                    failures += 1
                    print(f"FAIL {name}: " + "; ".join(problems) + "\n" + src)
    status = "PASS" if failures == 0 else "FAIL"
    print(f"{status} vm structs: {len(items)} programs; outcomes {dict(sorted(tally.items(), key=str))}; "
          f"{failures} failure(s)")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
