#!/usr/bin/env python3
"""R7: general member and postfix composition on the Runtime 2.0 VM.

  vm_postfix.py --nift ./nift [--jobs 4]

POSITIVE shapes run in five contexts (top level, an `if` block, a loop body, a
function called from the top level and a function called from a loop). Each
must stay entirely on the VM under NIFT_VM=require and print exactly what
legacy prints (stdout, stderr, exit status). The shapes cover call -> method,
index -> method, member -> method, method -> index, method -> member, nested
computed receivers, parenthesised receivers and multiline groups.

ONCE programs use side-effecting receiver, key and argument functions; their
markers prove each is evaluated exactly once, in source order.

ERRORS are VM-executed runtime errors: the grouped-chain missing-member and
index diagnostics must have legacy's exact stderr, position and exit status.

REFUSALS are checked by a real NIFT_VM=require run with a `print("before")`
preceding the construct: the whole unit must be refused before that effect,
then NIFT_VM=classify must report the recorded reason.

ALIASING programs assert the B5 reference semantics still hold through a
postfix member/index receiver (`a[0]` aliases the nested array).
"""
import argparse
import concurrent.futures as cf
import json
import os
import subprocess
import sys
import tempfile

FUNCS = (
    'fn(fs()) { return "  Hi  " }\n'
    'fn(fa()) { return [3, [4, 5], " ab "] }\n'
    'fn(fo()) { return {"k": [6, 7], "s": " xy "} }\n'
)

PRE = ('a := ["ab", "cd"]\ni := 1\n'
       'm := [[10, 20], [30, 40]]\nj := 0\n'
       'o := {"k": [1, 2, 3], "s": "  lo  "}\n'
       'n := 7\n')

POSITIVE = [
    "fs().trim().to_upper()",
    "fa()[1][1].to_string()",
    'fa()[2].trim().split(" ").join(",")',
    'fo()["k"][1].to_string()',
    'fo()["s"].trim()',
    "fa().first().to_string()",
    "fa()[1].map((x) => x + 1).join(\",\")",
    "(fs()).trim().to_upper()",
    '(fo())["k"][0]',
    "(fo()[\"k\"])[1]",
    "(fa()[1])[0]",
    "(a)[i]",
    "(a[i]).trim()",
    "(o).k.length()",
    "((a)).length()",
    '({"k": 8})["k"]',
    "([1, 2, 3])[2]",
    "m[i][j]",
    "(m[i])[i]",
    "(n + 1).to_string()",
    "o.s.trim()",
    "a[0].trim()",
    "[{\"k\": 5}].first()[\"k\"]",
    "[[1], [2]][1].first()",
    '("ab" + "cd").length()',
    "(o\n).k.length()",
    "(a\n)[i]",
]

ONCE = [
    # receiver once
    'fn(recv()) { print("r"); return " a " }\nprint(recv().trim())\n',
    # receiver once through a group
    'fn(recv()) { print("r"); return " a " }\nprint((recv()).trim())\n',
    # index receiver and key each once, in source order
    'fn(recv()) { print("r"); return ["x", " y "] }\nfn(key()) { print("k"); return 1 }\n'
    'print(recv()[key()].trim())\n',
    # index -> method: receiver and argument once
    'fn(recv()) { print("r"); return ["a b", "c d"] }\nfn(arg()) { print("a"); return "-" }\n'
    'print(recv()[0].replace(" ", arg()))\n',
    # call -> method -> method: one call, markers in order
    'fn(recv()) { print("r"); return "  z  " }\nprint(recv().trim().to_upper())\n',
    # grouped parenthesised receiver once
    'fn(recv()) { print("r"); return {"k": [9]} }\nprint((recv()).k[0])\n',
]

# Legacy composes a grouped chain link by link: the failing link quotes the
# receiver prefix through that link, both for members and for indexes.
ERRORS = [
    ("member chain", 'o := {"a": {"b": 1}}\nprint((o).a.zz)\n'),
    ("member after index", 'a := [{"a": 1}]\nprint((a)[0].zz)\n'),
    ("member after computed index", 'a := [{"a": 1}]\ni := 0\nprint((a)[i].zz)\n'),
    ("member after object index", 'o := [{"a": 1}]\nprint((o)[0].zz)\n'),
    ("member chain loop", 'o := {"a": {"b": 1}}\ni := 0\nwhile (i < 1) {\n  i += 1\n'
                          '  print((o).a.zz)\n}\n'),
    ("member chain fn-loop", 'o := {"a": {"b": 1}}\nfn(w()) {\n  print((o).a.zz)\n  return 0\n}\n'
                              'i := 0\nwhile (i < 1) { i += 1; print(w()) }\n'),
    ("member declaration initializer", 'o := {"a": {"b": 1}}\nx := (o).a.zz\nprint(x)\n'),
    ("index chain", 'a := [[1, 2], [3, 4]]\nprint((a)[9][0])\n'),
    ("index then member", 'a := [[1, 2], [3, 4]]\nprint((a)[9].k)\n'),
    ("index then missing member", 'a := [[1, 2], [3, 4]]\nprint((a)[9].zz)\n'),
    ("mixed member index chain", 'o := {"k": [[1, 2]]}\nprint((o).k[9][0])\n'),
    ("call result index chain", 'fn(fa()) { return [[1, 2]] }\nprint((fa())[9][0])\n'),
    ("final index", 'a := [[1, 2], [3, 4]]\nprint((a)[0][9])\n'),
    ("index chain then member", 'a := [[1, 2], [3, 4]]\nprint((a)[0][9].k)\n'),
    ("multiline member", 'o := {"a": 1}\nprint((o\n).zz)\n'),
    ("multiline index", 'a := [1, 2]\nprint((a\n)[9])\n'),
    # Loop code: a grouped path nested as a method/call receiver uses the
    # canonical wording; only a grouped path that is the whole print argument
    # keeps the textual wording.
    ("loop nested method", 'o := {"a": 1}\ni := 0\nwhile (i < 1) {\n  i += 1\n'
                           '  print((o).zz.length())\n}\n'),
    ("fn-loop nested method", 'o := {"a": 1}\nfn(w()) {\n  print((o).zz.length())\n  return 0\n}\n'
                              'i := 0\nwhile (i < 1) { i += 1; print(w()) }\n'),
    ("loop declaration initializer", 'o := {"a": 1}\ni := 0\nwhile (i < 1) {\n  i += 1\n'
                                      '  x := (o).zz.length()\n  print(x)\n}\n'),
    ("loop index nested method", 'a := [{"a": 1}]\ni := 0\nwhile (i < 1) {\n  i += 1\n'
                                  '  print((a)[0].zz.length())\n}\n'),
    ("loop member chain nested method", 'o := {"a": {"b": 1}}\ni := 0\nwhile (i < 1) {\n  i += 1\n'
                                         '  print((o).a.zz.length())\n}\n'),
    ("non-loop nested method control", 'o := {"a": 1}\nprint((o).zz.length())\n'),
    ("loop print-arg textual", 'o := {"a": 1}\ni := 0\nwhile (i < 1) {\n  i += 1\n'
                                '  print((o).zz)\n}\n'),
    ("loop print-arg index textual", 'a := [{"a": 1}]\ni := 0\nwhile (i < 1) {\n  i += 1\n'
                                      '  print((a)[0].zz)\n}\n'),
    # The print argument may be an index/member chain above the grouped member
    # read: that is still textual in loop code. A call, binary or assignment
    # wrapper is not.
    ("loop print-arg indexed grouped member", 'o := {"a": 1}\ni := 0\nwhile (i < 1) {\n  i += 1\n'
                                                '  print((o).zz[0])\n}\n'),
    ("fn-loop print-arg indexed grouped member", 'o := {"a": 1}\nfn(w()) {\n  print((o).zz[0])\n'
                                                  '  return 0\n}\ni := 0\nwhile (i < 1) { i += 1; print(w()) }\n'),
    ("loop print-arg indexed grouped member after index", 'a := [{"a": 1}]\ni := 0\nwhile (i < 1) {\n  i += 1\n'
                                                           '  print((a)[0].zz[0])\n}\n'),
    ("loop print-arg parenthesised indexed group", 'o := {"a": 1}\ni := 0\nwhile (i < 1) {\n  i += 1\n'
                                                    '  print(((o).zz[0]))\n}\n'),
    ("loop indexed grouped member binary wrapper", 'o := {"a": 1}\ni := 0\nwhile (i < 1) {\n  i += 1\n'
                                                    '  print((o).zz[0] + "")\n}\n'),
    ("loop indexed grouped member assignment", 'o := {"a": 1}\ni := 0\nwhile (i < 1) {\n  i += 1\n'
                                                '  x := (o).zz[0]\n  print(x)\n}\n'),
    ("non-loop indexed grouped member", 'o := {"a": 1}\nprint((o).zz[0])\n'),
    # An extra receiver group before the outer link: legacy reports the start
    # of that receiver-group text for a missing inner member.
    ("loop extra group index", 'o := {"a": 1}\ni := 0\nwhile (i < 1) {\n  i += 1\n'
                                '  print((o.zz)[0])\n}\n'),
    ("loop nested extra group index", 'o := {"a": 1}\ni := 0\nwhile (i < 1) {\n  i += 1\n'
                                       '  print(((o).zz)[0])\n}\n'),
    ("loop double extra group index", 'o := {"a": 1}\ni := 0\nwhile (i < 1) {\n  i += 1\n'
                                       '  print(((o.zz))[0])\n}\n'),
    ("fn-loop extra group index", 'o := {"a": 1}\nfn(w()) {\n  print((o.zz)[0])\n  return 0\n}\n'
                                   'i := 0\nwhile (i < 1) { i += 1; print(w()) }\n'),
    ("if extra group index", 'o := {"a": 1}\nif (true) { print((o.zz)[0]) }\n'),
    ("fn-top extra group index", 'o := {"a": 1}\nfn(w()) {\n  print((o.zz)[0])\n  return 0\n}\n'
                                  'print(w())\n'),
    ("non-loop extra group index", 'o := {"a": 1}\nprint((o.zz)[0])\n'),
    ("non-loop nested extra group index", 'o := {"a": 1}\nprint(((o).zz)[0])\n'),
    ("non-loop double extra group index", 'o := {"a": 1}\nprint(((o.zz))[0])\n'),
    ("loop extra group method call", 'o := {"a": 1}\ni := 0\nwhile (i < 1) {\n  i += 1\n'
                                      '  print(((o).zz).length())\n}\n'),
    ("non-loop extra group method call control", 'o := {"a": 1}\nprint(((o.zz)).length())\n'),
    ("extra group member link", 'o := {"a": {"b": 1}}\nprint(((o.zz)).a)\n'),
    ("extra group member chain", 'o := {"a": {"b": 1}}\nprint(((o).zz).a)\n'),
    # The outermost receiver-group start must survive intermediate index and
    # member links (receiver_site_ keeps the minimum).
    ("top outer group inner index index", 'o := {"a": 1}\nprint(((o).zz[0])[0])\n'),
    ("top outer group inner index member", 'o := {"a": 1}\nprint(((o).zz[0]).leaf)\n'),
    ("top outer group nested index member", 'o := {"a": 1}\nprint((((o).zz)[0]).leaf)\n'),
    ("loop outer group inner index index", 'o := {"a": 1}\ni := 0\nwhile (i < 1) {\n  i += 1\n'
                                            '  print(((o).zz[0])[0])\n}\n'),
    ("loop outer group inner index member", 'o := {"a": 1}\ni := 0\nwhile (i < 1) {\n  i += 1\n'
                                              '  print(((o).zz[0]).leaf)\n}\n'),
    ("fn-loop outer group inner index index", 'o := {"a": 1}\nfn(w()) {\n  print(((o).zz[0])[0])\n'
                                               '  return 0\n}\ni := 0\nwhile (i < 1) { i += 1; print(w()) }\n'),
    ("if outer group inner index member", 'o := {"a": 1}\nif (true) { print(((o).zz[0]).leaf) }\n'),
    ("fn-top outer group inner index member", 'o := {"a": 1}\nfn(w()) {\n  print(((o).zz[0]).leaf)\n'
                                               '  return 0\n}\nprint(w())\n'),
    # Loop assignment RHS uses the inner receiver-group start, not the outer
    # print-argument group start.
    ("loop assignment deep index", 'o := {"a": 1}\ni := 0\nwhile (i < 1) {\n  i += 1\n'
                                    '  x := ((o).zz[0])[0]\n}\n'),
    ("loop assignment deep member", 'o := {"a": 1}\ni := 0\nwhile (i < 1) {\n  i += 1\n'
                                     '  x := ((o).zz[0]).leaf\n}\n'),
    ("loop assignment nested deep member", 'o := {"a": 1}\ni := 0\nwhile (i < 1) {\n  i += 1\n'
                                            '  x := (((o).zz)[0]).leaf\n}\n'),
    ("fn-loop assignment deep index", 'o := {"a": 1}\nfn(w()) {\n  x := ((o).zz[0])[0]\n'
                                       '  return x\n}\ni := 0\nwhile (i < 1) { i += 1; print(w()) }\n'),
    ("fn-loop assignment deep member", 'o := {"a": 1}\nfn(w()) {\n  x := ((o).zz[0]).leaf\n'
                                        '  return x\n}\ni := 0\nwhile (i < 1) { i += 1; print(w()) }\n'),
    ("non-loop assignment deep index", 'o := {"a": 1}\nx := ((o).zz[0])[0]\nprint(x)\n'),
    # Matrix of loop assignment RHS grouped chains.
    ("loop assignment one group index", 'o := {"a": 1}\ni := 0\nwhile (i < 1) {\n  i += 1\n'
                                          '  x := (o.zz)[0]\n}\n'),
    ("loop assignment double group index", 'o := {"a": 1}\ni := 0\nwhile (i < 1) {\n  i += 1\n'
                                             '  x := ((o.zz))[0]\n}\n'),
    ("loop assignment inner group index", 'o := {"a": 1}\ni := 0\nwhile (i < 1) {\n  i += 1\n'
                                            '  x := ((o).zz)[0]\n}\n'),
    ("loop assignment no index", 'o := {"a": 1}\ni := 0\nwhile (i < 1) {\n  i += 1\n'
                                  '  x := (o.zz)\n}\n'),
    ("loop assignment double group no index", 'o := {"a": 1}\ni := 0\nwhile (i < 1) {\n  i += 1\n'
                                                '  x := ((o.zz))\n}\n'),
    ("loop assignment inner group no index", 'o := {"a": 1}\ni := 0\nwhile (i < 1) {\n  i += 1\n'
                                               '  x := ((o).zz)\n}\n'),
]

REFUSALS = [
    # Grouped call callees stay refused; legacy itself rejects them.
    ('fn(f()) { return 1 }\nprint("before")\nprint((f)())\n', "opaque:legacy-runtime-error"),
    # Grouped inline assignment receiver stays refused (D2 order hazard).
    ('b := [6]\nprint("before")\nprint((b = [20]).size())\n', "postfix-spelling"),
    # L43: the loop wording of a member read on a call result is refused.
    ('fn(fo()) { return {"k": 1} }\nprint("before")\ni := 0\nwhile (i < 1) {\n  i += 1\n'
     '  print(fo().k)\n}\n', "postfix-receiver:member"),
    # A string is not indexable: legacy errors; the VM keeps its kind refusal.
    ('s := "abc"\nprint("before")\nprint((s)[0])\n', "type:index"),
    # An unbound method name stays refused.
    ('s := "abc"\nprint("before")\nprint(s.zap())\n', "method:zap"),
    # Grouped safe links are deliberately not broadened.
    ('o := {"a": 1}\nprint("before")\nprint((o)?.a)\n', "expression:SafeMember"),
]

ALIASING = [
    'a := [[1]]\nb := a[0]\nb.push(2)\nprint(a.stringify())\n',
    'a := [{"k": 1}]\nb := a[0]\nb["k"] = 2\nprint(a[0]["k"])\n',
]

CONTEXTS = {
    "top": "{f}{p}{b}\n",
    "if": "{f}{p}if (true) {{\n{b}\n}}\n",
    "loop": "{f}{p}i0 := 0\nwhile (i0 < 2) {{\n  i0 += 1\n{b}\n}}\n",
    "fn-top": "{f}{p}fn(w0()) {{\n{b}\n  return 0\n}}\nprint(w0())\n",
    "fn-loop": "{f}{p}fn(w0()) {{\n{b}\n  return 0\n}}\ni0 := 0\nwhile (i0 < 2) {{ print(w0()); i0 += 1 }}\n",
}


def run(nift, work, source, mode):
    d = tempfile.mkdtemp(dir=work)
    with open(os.path.join(d, "t.f"), "w") as f:
        f.write(source)
    stats = os.path.join(d, "stats.jsonl")
    env = {"PATH": os.environ.get("PATH", "/usr/bin:/bin"), "HOME": d, "NIFT_VM": mode}
    if mode != "0":
        env["NIFT_VM_STATS"] = stats
    p = subprocess.run([os.environ.get("NIFT_TEST_TIMEOUT", "timeout"), "60", nift, "t.f"], cwd=d,
                       capture_output=True, env=env, stdin=subprocess.DEVNULL)
    record = None
    if os.path.exists(stats):
        rows = [json.loads(line) for line in open(stats) if line.strip()]
        record = rows[-1] if rows else None
    return (p.returncode, p.stdout, p.stderr.replace(os.fsencode(d), b"$D")), record


def positive(args, work, item):
    expr, ctx = item
    src = CONTEXTS[ctx].format(f=FUNCS, p=PRE, b="print(%s)" % expr)
    legacy, _ = run(args.nift, work, src, "0")
    vm, record = run(args.nift, work, src, "require")
    problems = []
    if vm != legacy:
        problems.append("legacy %r != vm %r" % (legacy, vm))
    if not record or record.get("outcome") not in ("vm", "vm-error"):
        problems.append("expected VM execution, got %s/%s" % (record and record.get("outcome"),
                                                             record and record.get("reason")))
    return "%s [%s]" % (expr, ctx), problems


def once(args, work, item):
    src, index = item
    legacy, _ = run(args.nift, work, src, "0")
    vm, record = run(args.nift, work, src, "require")
    problems = []
    if vm != legacy:
        problems.append("legacy %r != vm %r" % (legacy, vm))
    if not record or record.get("outcome") not in ("vm", "vm-error"):
        problems.append("expected VM execution, got %s/%s" % (record and record.get("outcome"),
                                                             record and record.get("reason")))
    return "once-%d" % index, problems


def error(args, work, item):
    name, src = item
    legacy, _ = run(args.nift, work, src, "0")
    vm, record = run(args.nift, work, src, "require")
    problems = []
    if vm != legacy:
        problems.append("legacy %r != vm %r" % (legacy, vm))
    if not record or record.get("outcome") != "vm-error":
        problems.append("expected VM-executed error, got %s/%s" % (record and record.get("outcome"),
                                                                   record and record.get("reason")))
    return "error %s" % name, problems


def refusal(args, work, item):
    src, want = item
    vm, record = run(args.nift, work, src, "require")
    _, classified = run(args.nift, work, src, "classify")
    problems = []
    if vm[0] == 0 or vm[1]:
        problems.append("not refused before effect: rc %s stdout %r" % (vm[0], vm[1]))
    if b"not compiled for the VM" not in vm[2]:
        problems.append("missing refusal diagnostic")
    if b"not compiled for the VM (%s)" % want.encode() not in vm[2]:
        problems.append("expected refusal %s" % want)
    if not classified or classified.get("reason") != want:
        problems.append("classify reason %s != %s" % (classified and classified.get("reason"), want))
    return "refusal %s" % want, problems


def aliasing(args, work, item):
    legacy, _ = run(args.nift, work, item, "0")
    vm, record = run(args.nift, work, item, "require")
    problems = []
    if vm != legacy:
        problems.append("legacy %r != vm %r" % (legacy, vm))
    if not record or record.get("outcome") not in ("vm", "vm-error"):
        problems.append("expected VM execution, got %s/%s" % (record and record.get("outcome"),
                                                             record and record.get("reason")))
    return "aliasing", problems


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--nift", required=True)
    ap.add_argument("--jobs", type=int, default=4)
    args = ap.parse_args()
    args.nift = os.path.abspath(args.nift)
    positives = [(e, c) for e in POSITIVE for c in CONTEXTS]
    items = ([("positive", p) for p in positives] + [("once", (s, k)) for k, s in enumerate(ONCE)] +
             [("error", e) for e in ERRORS] + [("refusal", r) for r in REFUSALS] +
             [("aliasing", s) for s in ALIASING])
    failures = 0
    with tempfile.TemporaryDirectory(prefix="vm-postfix-") as work:
        def check(item):
            kind, payload = item
            fn = {"positive": lambda p: positive(args, work, p), "once": lambda p: once(args, work, p),
                  "error": lambda p: error(args, work, p), "refusal": lambda p: refusal(args, work, p),
                  "aliasing": lambda p: aliasing(args, work, p)}[kind]
            return fn(payload)
        with cf.ThreadPoolExecutor(args.jobs) as pool:
            for name, problems in pool.map(check, items):
                if problems:
                    failures += 1
                    print("FAIL %s: %s" % (name, "; ".join(problems)))
    total = len(items)
    print("%s vm postfix: %d programs (%d positive, %d once, %d error, %d refusal, %d aliasing); %d failure(s)"
          % ("PASS" if failures == 0 else "FAIL", total, len(positives), len(ONCE), len(ERRORS),
             len(REFUSALS), len(ALIASING), failures))
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
