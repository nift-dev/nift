#!/usr/bin/env python3
"""Runtime 2.0 CP12: the approved-difference policies reject real bugs.

  vm_policy_negative.py

Review CP12 round 1 (mask.py) showed the first D-018a/D-018c policies
approving synthetic VM bugs whenever some evidence existed anywhere in the
run: an unrelated 3.5 -> 3, changed loop counters, dropped iterations, a
missing final line, `inf` matched inside words, a numeric stop masking later
lines, wrong error kinds and positions. This suite pins the narrowed
policies (vm_policies.py): every synthetic bug below must be classified
'diff' even though the statistics carry the evidence a genuine run of the
same shape would have; the positive controls (genuine D-018 shapes) must
stay approved. No binary needed; exit 1 on any failure.
"""
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import vm_policies  # noqa: E402
import json

_R3_PINS = {row["name"]: row for row in
            json.load(open(os.path.join(HERE, "r3", "approved.json")))}


def _pin(name):
    row = _R3_PINS[name]
    src = bytes.fromhex(row["source"])
    legacy = (bytes.fromhex(row["legacy"][0]), bytes.fromhex(row["legacy"][1]), row["legacy"][2])
    vm = (bytes.fromhex(row["vm"][0]), bytes.fromhex(row["vm"][1]), row["vm"][2])
    return src, legacy, vm, row.get("file", "")


def _edit_vm(vm, stdout=None, stderr=None):
    return (vm[0] if stdout is None else stdout, vm[1] if stderr is None else stderr, vm[2])


A, C = "approved", "diff"
NUM, DIAG, REC = "D-018a numbers", "D-018c diagnostics", "D-001#4 recursion"
INTERP = "D-018c interpolation"
TH = "CP23 thread host-error context"
R3 = "R3 lexical declarations"


def d(line, col, msg):
    return b"error: /x/p.f:%d:%d: %s\n" % (line, col, msg)


def st(**kw):
    base = {"outcome": "vm", "large_in_loop_path": 1, "large_lines": [], "derived_lines": [], "line": 0, "column": 0}
    base.update(kw)
    return base


# A loop printing a large value and a counter, then an unrelated result:
#   while (i < 3) { print(w + 2); print(i); i++ }  print(7 / 2)
LEG = b"9007199254740992\n0\n9007199254740992\n1\n9007199254740992\n2\n3.5\n"
VM = b"9007199254740993\n0\n9007199254740993\n1\n9007199254740993\n2\n3.5\n"
EVID = st(large_in_loop_path=3, large_lines=[0, 2, 4])  # the lines `w + 2` is printed on

# Re-evaluation: `t := loud(w + i) + 2` prints "loud" twice on legacy.
RE_LEG, RE_VM = b"before\nloud\nloud\n9007199254740993\n7\n", b"before\nloud\n9007199254740993\n7\n"
RE_EVID = st(large_lines=[2])

# Numeric stop: the VM stops with an overflow in loop code where legacy went on in doubles.
STOP_SRC = b"print(\"before\")\ni := 0\nwhile (i < 1) { i += 1\nprint(cube(4000000)) }\n"
STOP_VM = (b"before\n", d(4, 7, b"signed 64-bit integer overflow"), 1)
STOP_EVID = st(outcome="vm-error", error_in_loop_path=True, large_lines=[1], line=4, column=7)

# Diagnostics sources.
SRC_RET = b"fn(f(a)) { return a[2] }\nprint(f([1]))\n"
SRC_LOOP = (b"fn(g(a, k)) {\nreturn a[k]\n}\na := [1, 2]\nk := 0\nwhile (k < 4) { print(g(a, k))\nk += 1 }\n"
            b"x := 1\n\n\n\nprint(x)\n")
SRC_BIND = b"fn(f(a)) {\nx := 1\nx = a\nreturn x }\ni := 0\nwhile (i < 1) { i += 1\nprint(f(\"s\")) }\n"
LOOP_ERR = st(outcome="vm-error", error_in_loop_path=True, large_in_loop_path=0, line=2, column=8)

CASES = [
    # --- positive controls (genuine shapes) ---
    ("numbers: large values on attributed lines (no policy: pinned in vm_golden.py)", (LEG, b"", 0), (VM, b"", 0), EVID, None, C, None),
    ("numbers: re-evaluated call printed twice (no policy: pinned in vm_golden.py)", (RE_LEG, b"", 0), (RE_VM, b"", 0), RE_EVID, None, C, None),
    ("numbers: small consequence of a large operand (no policy: pinned in vm_golden.py)", (b"0\n", b"", 0), (b"1\n", b"", 0),
     st(large_lines=[0], derived_lines=[0]), None, C, None),
    ("numbers: boolean consequence of a large operand (no policy: pinned in vm_golden.py)", (b"false\n", b"", 0), (b"true\n", b"", 0),
     st(large_lines=[0], derived_lines=[0]), None, C, None),
    ("numbers: overflow stop, legacy went on (no policy: pinned in vm_golden.py)", (b"before\n6.4e+19\nafter\n", b"", 0), STOP_VM, STOP_EVID,
     STOP_SRC, C, None),
    ("numbers: overflow stop, legacy failed later (no policy: pinned in vm_golden.py)", (b"before\n6.4e+19\n", d(9, 1, b"invalid index"), 1), STOP_VM,
     STOP_EVID, STOP_SRC, C, None),
    ("diagnostics: return prefix, same line", (b"", d(1, 12, b"return: JSON array index 2 is out of range in 'a[2]'"), 1),
     (b"", d(1, 19, b"JSON array index 2 is out of range in 'a[2]'"), 1),
     st(outcome="vm-error", large_in_loop_path=0, line=1, column=19), SRC_RET, A, DIAG),
    ("diagnostics: loop wording, index carried by a parameter (unverifiable)", (b"", d(6, 23, b"invalid index"), 1),
     (b"", d(2, 8, b"JSON array index 2 is out of range in 'a[k]'"), 1), LOOP_ERR, SRC_LOOP, C, None),
    ("diagnostics: loop binding wording (refused at compile time instead)", (b"", d(7, 7, b"cannot change binding type: x"), 1),
     (b"", d(3, 1, b"cannot assign string to int binding 'x'"), 1),
     st(outcome="vm-error", error_in_loop_path=True, large_in_loop_path=0, line=3, column=1), SRC_BIND, C, None),
    ("diagnostics: return prefix only, same position", (b"", d(5, 14, b"return: print: value is not directly renderable"), 1),
     (b"", d(5, 14, b"print: value is not directly renderable"), 1),
     st(outcome="vm-error", line=5, column=14), b"\n\n\n\nf := () => { print(v) }\n", A, "D-009#5 return prefix"),
    ("diagnostics: return prefix but different message", (b"", d(5, 16, b"return: print: value is not directly renderable"), 1),
     (b"", d(5, 16, b"print: other"), 1), st(outcome="vm-error", line=5, column=16), None, C, None),
    ("diagnostics: return prefix but different position", (b"", d(5, 12, b"return: print: value is not directly renderable"), 1),
     (b"", d(5, 12, b"print: value is not directly renderable"), 1),
     st(outcome="vm-error", line=5, column=12), b"\n\n\n\nf := () => { print(v) }\n", C, None),
    ("recursion beyond legacy's depth", (b"0\n", d(1, 1, b"callable recursion depth exceeded: d"), 1),
     (b"0\n1\n", b"", 0), st(beyond_legacy_depth=True, large_in_loop_path=0), None, A, REC),

    # --- synthetic VM bugs with the evidence a genuine run would carry: all rejected ---
    ("unrelated result 3.5 -> 3", (LEG, b"", 0), (VM[:-4] + b"3\n", b"", 0), EVID, None, C, None),
    ("loop counters changed", (LEG, b"", 0), (VM.replace(b"\n0\n", b"\n5\n").replace(b"\n1\n", b"\n5\n"), b"", 0),
     EVID, None, C, None),
    ("dropped last iteration", (LEG, b"", 0), (b"9007199254740993\n0\n9007199254740993\n1\n3.5\n", b"", 0), EVID, None,
     C, None),
    ("dropped two iterations", (LEG, b"", 0), (b"9007199254740993\n0\n3.5\n", b"", 0), EVID, None, C, None),
    ("missing final line", (LEG, b"", 0), (VM[:-4], b"", 0), EVID, None, C, None),
    ("sign flip -3.5", (LEG, b"", 0), (VM[:-4] + b"-3.5\n", b"", 0), EVID, None, C, None),
    ("inf instead of a number on an unattributed line", (LEG, b"", 0), (VM[:-4] + b"inf\n", b"", 0), EVID, None, C,
     None),
    ("extra VM line", (LEG, b"", 0), (VM + b"extra\n", b"", 0), EVID, None, C, None),
    ("small number changed beside a large one", (b"n 9007199254740992 i 0\n", b"", 0),
     (b"n 9007199254740993 i 1\n", b"", 0), st(large_lines=[0]), None, C, None),
    ("boolean flipped without a large operand", (b"9007199254740992 false\n", b"", 0),
     (b"9007199254740993 true\n", b"", 0), st(large_lines=[0]), None, C, None),
    ("digits inside words", (b"user42 info\n", b"", 0), (b"user43 1o\n", b"", 0), st(large_lines=[0], derived_lines=[0]),
     None, C, None),
    ("inf inside a word", (b"info\n", b"", 0), (b"9007199254740993o\n", b"", 0), st(large_lines=[0], derived_lines=[0]),
     None, C, None),
    ("text changed on an attributed line", (b"value 9007199254740992\n", b"", 0), (b"other 9007199254740993\n", b"", 0),
     st(large_lines=[0]), None, C, None),
    ("legacy line deleted, not a repeat", (b"a\nb\nc\n", b"", 0), (b"a\nc\n", b"", 0), st(large_lines=[0, 1, 2]), None,
     C, None),
    ("repeat deleted where no event is attributed", (RE_LEG, b"", 0), (RE_VM, b"", 0), st(large_lines=[3]), None, C,
     None),
    ("numbers changed without per-line evidence", (LEG, b"", 0), (VM, b"", 0), st(large_in_loop_path=3), None, C,
     None),
    ("stop not attributed to a large-number event", (b"before\n6.4e+19\nafter\n", b"", 0), STOP_VM,
     dict(STOP_EVID, large_lines=[0]), STOP_SRC, C, None),
    ("stop outside loop-evaluator code", (b"before\n6.4e+19\nafter\n", b"", 0), STOP_VM,
     dict(STOP_EVID, error_in_loop_path=False), STOP_SRC, C, None),
    ("stop located elsewhere by the statistics", (b"before\n6.4e+19\nafter\n", b"", 0), STOP_VM,
     dict(STOP_EVID, line=2, column=1), STOP_SRC, C, None),
    ("non-numeric VM stop masking legacy's lines", (b"before\n6.4e+19\nafter\n", b"", 0),
     (b"before\n", d(4, 7, b"division by zero"), 1), dict(STOP_EVID, reason="division by zero"), STOP_SRC, C, None),
    ("legacy other error, VM overflow (mask.py)", (b"a\n", d(9, 1, b"division by zero"), 1),
     (b"", d(2, 1, b"signed 64-bit integer overflow"), 1), {"outcome": "vm-error", "large_in_loop_path": 1}, None, C,
     None),
    ("long legacy output, early VM overflow (mask.py)", (b"1\n2\n3\nDONE\n", b"", 0),
     (b"", d(2, 1, b"signed 64-bit integer overflow"), 1), {"outcome": "vm-error", "large_in_loop_path": 1}, None, C,
     None),
    ("diagnostics: loop error, legacy position not a loop or call site", (b"", d(8, 1, b"invalid index"), 1),
     (b"", d(2, 8, b"JSON array index 2 is out of range in 'a[k]'"), 1), LOOP_ERR, SRC_LOOP, C, None),
    ("diagnostics: VM position not the quoted expression", (b"", d(6, 23, b"invalid index"), 1),
     (b"", d(2, 8, b"JSON array index 2 is out of range in 'b[k]'"), 1), LOOP_ERR, SRC_LOOP, C, None),
    ("diagnostics: invalid index mapped to a member error", (b"", d(6, 23, b"invalid index"), 1),
     (b"", d(2, 8, b"value has no member: zzz"), 1), LOOP_ERR, SRC_LOOP, C, None),
    ("diagnostics: other error kind", (b"", d(6, 23, b"division by zero"), 1),
     (b"", d(2, 8, b"modulo by zero"), 1), LOOP_ERR, SRC_LOOP, C, None),
    ("diagnostics: later position on another line, not loop code", (b"", d(1, 12, b"return: division by zero"), 1),
     (b"", d(2, 7, b"division by zero"), 1), st(outcome="vm-error", line=2, column=7), b"x\nprint(1 / 0)\n", C, None),
    ("diagnostics: VM statistics are not consulted", (b"", d(1, 12, b"return: JSON array index 2 is out of range "
                                                              b"in 'a[2]'"), 1),
     (b"", d(1, 19, b"JSON array index 2 is out of range in 'a[2]'"), 1),
     st(outcome="vm-error", large_in_loop_path=0, line=1, column=12), SRC_RET, A, DIAG),
    ("diagnostics: binding name changed", (b"", d(7, 7, b"cannot change binding type: x"), 1),
     (b"", d(3, 1, b"cannot assign string to int binding 'y'"), 1),
     st(outcome="vm-error", error_in_loop_path=True, large_in_loop_path=0, line=3, column=1), SRC_BIND, C, None),
    ("diagnostics: positions differ and no source", (b"", d(1, 12, b"return: division by zero"), 1),
     (b"", d(1, 19, b"division by zero"), 1), st(outcome="vm-error", line=1, column=19, path="/nonexistent/p.f"),
     None, C, None),
    ("diag loop any position (mask.py)", (b"", d(40, 1, b"division by zero"), 1), (b"", d(2, 1, b"division by zero"), 1),
     {"outcome": "vm-error", "error_in_loop_path": True}, None, C, None),
    ("diag no loop, later pos far (mask.py)", (b"", d(2, 1, b"division by zero"), 1),
     (b"", d(90, 1, b"division by zero"), 1), {"outcome": "vm-error"}, None, C, None),
    ("diag invalid index -> any index msg (mask.py)", (b"", d(2, 1, b"invalid index"), 1),
     (b"", d(2, 1, b"JSON object has no key 'zzz'"), 1), {"outcome": "vm-error", "error_in_loop_path": True}, None, C,
     None),
    ("recursion without evidence", (b"0\n", d(1, 1, b"callable recursion depth exceeded: d"), 1), (b"0\n1\n", b"", 0),
     st(large_in_loop_path=0), None, C, None),
    ("fallback outcome", (b"", d(2, 1, b"x"), 1), (b"", d(2, 2, b"x"), 1), {"outcome": "fallback"}, None, C, None),
]

SRC_LOOPC = b"fn(g(a)) {\nreturn a[2]\n}\na := [1, 2]\nk := 0\nwhile (k < 4) { print(g(a))\nk += 1 }\n"
SRC_DIV2 = b"z := 0\nx := 4 / 2 + 1 / z\n"
SRC_MOD = b"x := 7\nm := 0 - 7\nprint(x % 3)\nprint(m % 3)\n"
MASK2 = [  # review round 2 (mask2.py): the evidence the *buggy* VM emits itself
    ("spurious overflow on small operands, self-attributed", (b"before\n3000\nafter\nDONE\n", b"", 0),
     (b"before\n", d(3, 7, b"signed 64-bit integer overflow"), 1),
     st(outcome="vm-error", error_in_loop_path=True, large_lines=[1], line=3, column=7),
     b"print(\"before\")\ni := 0\nwhile (i < 1) { i += 1\nprint(i * 3000) }\nprint(\"after\")\n", C, None),
    ("10 - 3 -> 13 on a derived line", (b"0 7\n", b"", 0), (b"0 13\n", b"", 0), st(large_lines=[0], derived_lines=[0]),
     None, C, None),
    ("2 + 2 -> 2^60, self-attested large result", (b"x 4\n", b"", 0), (b"x 1152921504606846976\n", b"", 0),
     st(large_lines=[0]), None, C, None),
    ("0.5 * 4 -> 1e+300", (b"2\n", b"", 0), (b"1e+300\n", b"", 0), st(large_lines=[0]), None, C, None),
    ("dropped one of three identical lines", (b"tick\ntick\ntick\nend\n", b"", 0), (b"tick\ntick\nend\n", b"", 0),
     st(large_lines=[0, 1, 2]), None, C, None),
    ("division by zero at the wrong '/' on the line", (b"", d(2, 1, b"division by zero"), 1),
     (b"", d(2, 6, b"division by zero"), 1), st(outcome="vm-error", large_in_loop_path=0, line=2, column=6), SRC_DIV2,
     C, None),
    ("division by zero at the right '/'", (b"", d(2, 1, b"division by zero"), 1),
     (b"", d(2, 14, b"division by zero"), 1), st(outcome="vm-error", large_in_loop_path=0, line=2, column=14), SRC_DIV2,
     A, DIAG),
    ("invalid index -> wrong index number", (b"", d(6, 23, b"invalid index"), 1),
     (b"", d(2, 8, b"JSON array index 7 is out of range in 'a[2]'"), 1), LOOP_ERR, SRC_LOOPC, C, None),
    ("invalid index -> right index number", (b"", d(6, 23, b"invalid index"), 1),
     (b"", d(2, 8, b"JSON array index 2 is out of range in 'a[2]'"), 1), LOOP_ERR, SRC_LOOPC, A, DIAG),
    ("binding message, right name, wrong types", (b"", d(7, 7, b"cannot change binding type: x"), 1),
     (b"", d(3, 1, b"cannot assign bool to array binding 'x'"), 1),
     st(outcome="vm-error", error_in_loop_path=True, large_in_loop_path=0, line=3, column=1), SRC_BIND, C, None),
    ("invalid index target -> other key text", (b"", d(1, 17, b"invalid index target"), 1),
     (b"", d(1, 17, b"index out of range: k"), 1),
     st(outcome="vm-error", error_in_loop_path=True, large_in_loop_path=0, line=1, column=17),
     b"while (i < 1) { a[k] = 1 }\n", C, None),
    ("Mod fast path sign", (b"1\n-1\n", b"", 0), (b"1\n1\n", b"", 0), st(large_in_loop_path=0), SRC_MOD, C, None),
]
CASES += MASK2

# Owner 2026-10-30 (CP23 parity attribution): D-018c recognises `return: `
# after a `thread: ` / `future: ` context prefix, and the location of the
# sha256_file host failure. Everything else stays a difference.
SRC_TH = b"fn(bad()) { return 1 / 0 }\nt := thread(bad)\nprint(t.join())\n"
SRC_FU = b"fn[async](bad()) { return 1 / 0 }\nf := bad()\nprint(await f)\n"
SRC_SHA = b"fn(work(p)) { return sha256_file(p) }\nt := thread(work, \"x\")\nprint(t.join())\n"
SRC_SHA2 = b"fn(work(p)) { return sha256_file(p) + sha256_file(p) }\nprint(work(\"x\"))\n"
TE = st(outcome="vm-error", large_in_loop_path=0)
CASES += [
    ("thread return prefix, actual node", (b"", d(1, 13, b"thread: return: division by zero"), 1),
     (b"", d(1, 20, b"thread: division by zero"), 1), TE, SRC_TH, A, DIAG),
    ("future return prefix, actual node", (b"", d(1, 20, b"future: return: division by zero"), 1),
     (b"", d(1, 27, b"future: division by zero"), 1), TE, SRC_FU, A, DIAG),
    ("thread prefix, VM at the return", (b"", d(1, 13, b"thread: return: division by zero"), 1),
     (b"", d(1, 13, b"thread: division by zero"), 1), TE, SRC_TH, C, None),
    ("thread prefix dropped by the VM", (b"", d(1, 13, b"thread: return: division by zero"), 1),
     (b"", d(1, 20, b"division by zero"), 1), TE, SRC_TH, C, None),
    ("thread prefix, other message", (b"", d(1, 13, b"thread: return: division by zero"), 1),
     (b"", d(1, 20, b"thread: modulo by zero"), 1), TE, SRC_TH, C, None),
    ("thread vs future context", (b"", d(1, 13, b"thread: return: division by zero"), 1),
     (b"", d(1, 20, b"future: division by zero"), 1), TE, SRC_TH, C, None),
    ("other prefix is not stripped", (b"", d(1, 13, b"task: return: division by zero"), 1),
     (b"", d(1, 20, b"task: division by zero"), 1), TE, SRC_TH, C, None),
    ("mutex context lost (CP23 defect)", (b"", d(1, 14, b"thread: mutex: unlock by non-owner"), 1),
     (b"", d(1, 14, b"mutex: unlock by non-owner"), 1), TE, b"fn(bad(m)) { m.unlock(); return true }\n", C, None),
    ("sha256_file at the failing call", (b"", d(1, 15, b"sha256_file: cannot open path"), 1),
     (b"", d(1, 22, b"sha256_file: cannot open path"), 1), TE, SRC_SHA, A, DIAG),
    ("sha256_file, VM at another column", (b"", d(1, 15, b"sha256_file: cannot open path"), 1),
     (b"", d(1, 24, b"sha256_file: cannot open path"), 1), TE, SRC_SHA, C, None),
    ("sha256_file, wording changed", (b"", d(1, 15, b"sha256_file: cannot open path"), 1),
     (b"", d(1, 22, b"sha256_file: no such file"), 1), TE, SRC_SHA, C, None),
    ("sha256_file, call not unique", (b"", d(1, 15, b"sha256_file: cannot open path"), 1),
     (b"", d(1, 22, b"sha256_file: cannot open path"), 1), TE, SRC_SHA2, C, None),
    ("other host failure not recognised", (b"", d(1, 15, b"read_file: cannot open path"), 1),
     (b"", d(1, 22, b"read_file: cannot open path"), 1), TE,
     b"fn(work(p)) { return read_file(p) }\nprint(work(\"x\"))\n", C, None),
]

# Owner 2026-10-30: D-018c subcase for arithmetic Errors raised inside `$[...]`
# (legacy: at the string, or at `print` with `print: `; VM: the operation).
SRC_IP = b"x := 2.5\nprint(\"v=$[x % 3].\")\n"
SRC_IS = b"x := 0\ns := \"v=$[1 / x]\"\n"
SRC_IAMB = b"fn(z()) { return 0 }\na := z()\nb := z()\ns := \"v=$[1 / a] $[1 / b]\"\n"
SRC_IMULTI = b"x := 0\nprint(\"a\", \"b$[1 / x]\")\n"
SRC_IOUT = b"x := 0\nprint(1 / x)\n"
MOD_I = b"modulo requires integer-valued operands"
CASES += [
    ("interpolation in print: operation vs print", (b"", d(2, 1, b"print: " + MOD_I), 1),
     (b"", d(2, 12, MOD_I), 1), TE, SRC_IP, A, INTERP),
    # Already D-018c proper: legacy reports the declaration statement (no prefix).
    ("interpolation in a declaration: operation vs string", (b"", d(2, 6, b"division by zero"), 1),
     (b"", d(2, 11, b"division by zero"), 1), TE, SRC_IS, A, DIAG),
    ("interpolation: VM at the wrong operation column", (b"", d(2, 1, b"print: " + MOD_I), 1),
     (b"", d(2, 13, MOD_I), 1), TE, SRC_IP, C, None),
    ("interpolation: legacy not at the print or string", (b"", d(2, 2, b"print: " + MOD_I), 1),
     (b"", d(2, 12, MOD_I), 1), TE, SRC_IP, C, None),
    ("interpolation: message changed", (b"", d(2, 1, b"print: " + MOD_I), 1),
     (b"", d(2, 12, b"modulo by zero"), 1), TE, SRC_IP, C, None),
    ("print prefix dropped outside any interpolation", (b"", d(2, 1, b"print: division by zero"), 1),
     (b"", d(2, 7, b"division by zero"), 1), TE, SRC_IOUT, C, None),
    ("print with two arguments: origin not attributable", (b"", d(2, 1, b"print: division by zero"), 1),
     (b"", d(2, 18, b"division by zero"), 1), TE, SRC_IMULTI, C, None),
    ("two operations can fail: ambiguous origin", (b"", d(4, 6, b"division by zero"), 1),
     (b"", d(4, 11, b"division by zero"), 1), TE, SRC_IAMB, C, None),
    ("interpolation: side effect lost", (b"side\n", d(2, 6, b"division by zero"), 1),
     (b"", d(2, 11, b"division by zero"), 1), TE, SRC_IS, C, None),
    ("interpolation: non-finite result located", (b"", d(2, 1, b"print: arithmetic result is not finite"), 1),
     (b"", d(2, 12, b"arithmetic result is not finite"), 1), TE, b"x := 1e308\nprint(\"v=$[x * 10].\")\n", A, INTERP),
    ("interpolation: finite result claimed not finite", (b"", d(2, 1, b"print: arithmetic result is not finite"), 1),
     (b"", d(2, 12, b"arithmetic result is not finite"), 1), TE, b"x := 1e300\nprint(\"v=$[x * 10].\")\n", C, None),
    ("interpolation: non-arithmetic error", (b"", d(2, 6, b"value has no member: zz"), 1),
     (b"", d(2, 11, b"value has no member: zz"), 1), TE, SRC_IS, C, None),
]

# D-060 (owner, 2026-10-30): an uncaught Host Error crossing a thread boundary
# keeps `thread: ` per boundary on the VM; legacy reports the bare message.
W = b"fn(work(p)) { return sha256_file(p) }\n"
SRC_T1 = W + b"t := thread(work, \"x\")\nprint(t.join())\n"
SRC_T2 = W + b"fn(outer(p)) { t := thread(work, p)\nreturn t.join() }\nt2 := thread(outer, \"x\")\nprint(t2.join())\n"
SRC_TSYNC = W + b"print(work(\"x\"))\n"
SRC_TBOTH = W + b"print(work(\"y\"))\nt := thread(work, \"x\")\nprint(t.join())\n"
SRC_TTRY = W + b"t := thread(work, \"x\")\ntry { print(t.join()) } catch(e) { print(1) }\n"
SHA = b"sha256_file: cannot open path"
CASES += [
    ("thread host error: one boundary", (b"", d(1, 15, SHA), 1), (b"", d(1, 22, b"thread: " + SHA), 1), TE, SRC_T1,
     A, TH),
    ("thread host error: two nested boundaries", (b"", d(1, 15, SHA), 1),
     (b"", d(1, 22, b"thread: thread: " + SHA), 1), TE, SRC_T2, A, TH),
    ("thread host error: one prefix for two boundaries", (b"", d(1, 15, SHA), 1),
     (b"", d(1, 22, b"thread: " + SHA), 1), TE, SRC_T2, C, None),
    ("thread host error: two prefixes for one boundary", (b"", d(1, 15, SHA), 1),
     (b"", d(1, 22, b"thread: thread: " + SHA), 1), TE, SRC_T1, C, None),
    ("thread prefix on a synchronous host error", (b"", d(1, 15, b"return: " + SHA), 1),
     (b"", d(1, 22, b"thread: " + SHA), 1), TE, SRC_TSYNC, C, None),
    ("thread prefix where the function is also called directly", (b"", d(1, 15, SHA), 1),
     (b"", d(1, 22, b"thread: " + SHA), 1), TE, SRC_TBOTH, C, None),
    ("thread prefix in a program with try/catch", (b"", d(1, 15, SHA), 1),
     (b"", d(1, 22, b"thread: " + SHA), 1), TE, SRC_TTRY, C, None),
    ("thread prefix: host message changed", (b"", d(1, 15, SHA), 1),
     (b"", d(1, 22, b"thread: sha256_file: no such file"), 1), TE, SRC_T1, C, None),
    ("thread prefix: VM at another column", (b"", d(1, 15, SHA), 1),
     (b"", d(1, 24, b"thread: " + SHA), 1), TE, SRC_T1, C, None),
    ("thread prefix: other host operation", (b"", d(1, 15, b"read_file: cannot open path"), 1),
     (b"", d(1, 22, b"thread: read_file: cannot open path"), 1), TE,
     b"fn(work(p)) { return read_file(p) }\nt := thread(work, \"x\")\nprint(t.join())\n", C, None),
    ("thread prefix: stdout differs", (b"a\n", d(1, 15, SHA), 1), (b"", d(1, 22, b"thread: " + SHA), 1), TE, SRC_T1,
     C, None),
]


# D-018c audit (owner decisions: cp12-engine-selection rows 4 and 5;
# vm_policies.py): loop-prepared call-site attribution for an arithmetic error
# and a numeric to_int failure in a print argument. The VM position must be the
# independently derived failing node, not merely somewhere in the callee.
AR_SRC = b"fn(w0()) {\n  r := null\n  r += 1\n}\ni := 0\nwhile (i < 1) { i += 1\nprint(w0()) }\n"
AR = b"arithmetic operators require numeric operands"
CASES += [
    ("arithmetic loop callee: exact failing node", (b"", d(7, 7, AR), 1), (b"", d(3, 3, AR), 1),
     st(outcome="vm-error", error_in_loop_path=True), AR_SRC, A, DIAG),
    ("arithmetic loop callee: VM at another node in the callee", (b"", d(7, 7, AR), 1),
     (b"", d(2, 3, AR), 1), st(outcome="vm-error", error_in_loop_path=True), AR_SRC, C, None),
    ("arithmetic loop callee: VM outside the callee", (b"", d(7, 7, AR), 1),
     (b"", d(6, 17, AR), 1), st(outcome="vm-error", error_in_loop_path=True), AR_SRC, C, None),
    ("arithmetic loop callee: legacy position is not the call", (b"", d(6, 17, AR), 1),
     (b"", d(3, 3, AR), 1), st(outcome="vm-error", error_in_loop_path=True), AR_SRC, C, None),
    ("arithmetic loop callee: message changed", (b"", d(7, 7, AR), 1),
     (b"", d(3, 3, b"division by zero"), 1), st(outcome="vm-error", error_in_loop_path=True), AR_SRC, C, None),
    ("arithmetic loop callee: ambiguous callee body",
     (b"", d(7, 7, AR), 1), (b"", d(3, 3, AR), 1), st(outcome="vm-error", error_in_loop_path=True),
     b"fn(w0()) {\n  r := null\n  r += 1\n  r += 2\n}\ni := 0\nwhile (i < 1) { i += 1\nprint(w0()) }\n",
     C, None),
    ("arithmetic loop callee: undeclared call",
     (b"", d(1, 7, AR), 1), (b"", d(3, 3, AR), 1), st(outcome="vm-error", error_in_loop_path=True),
     b"fn(w0()) {\n  r := null\n  r += 1\n}\ni := 0\nwhile (i < 1) { i += 1\nprint(zz()) }\n", C, None),
]

SRC_SHORT = b"a := [1]\nj := 2\nk := 3\ni := 0\nwhile (i < 1) { i += 1\nx := (!(a[j]))\n}\n"
SHORT = b"invalid index"
CASES += [
    ("loop invalid index: short wording, unique index node", (b"", d(6, 8, SHORT), 1),
     (b"", d(6, 9, SHORT), 1), st(outcome="vm-error", error_in_loop_path=True), SRC_SHORT, A, DIAG),
    ("loop invalid index: short wording, VM at the parenthesis", (b"", d(6, 8, SHORT), 1),
     (b"", d(6, 10, SHORT), 1), st(outcome="vm-error", error_in_loop_path=True), SRC_SHORT, C, None),
    ("loop invalid index: two index candidates", (b"", d(6, 8, SHORT), 1),
     (b"", d(6, 9, SHORT), 1), st(outcome="vm-error", error_in_loop_path=True),
     b"a := [1]\nj := 2\nk := 3\ni := 0\nwhile (i < 1) { i += 1\nx := (!(a[j] + a[k]))\n}\n", C, None),
]




# R3 binding-type diagnostics are exact witnesses (former-replay calls-6).
import binding_type_witnesses as _btw  # noqa: E402
BT = "R3 binding-type witness"
_bt_src, _bt = next(iter(_btw.WITNESSES.items()))
_bt_source = _bt["source"].encode()
_bt_leg = (_bt["legacy_out"].encode(), d(_bt["legacy"][0], _bt["legacy"][1], _bt["legacy"][2].encode()), 1)
_bt_vm = (_bt["vm_out"].encode(), d(_bt["vm"][0], _bt["vm"][1], _bt["vm"][2].encode()), 1)
CASES += [
    ("binding-type witness: exact source/results", _bt_leg, _bt_vm, st(outcome="vm-error"), _bt_source, A, BT),
    ("binding-type witness: wrong message", _bt_leg,
     (b"", d(_bt["vm"][0], _bt["vm"][1], b"other"), 1), st(outcome="vm-error"), _bt_source, C, None),
    ("binding-type witness: wrong position", _bt_leg,
     (b"", d(_bt["vm"][0], _bt["vm"][1] + 1, _bt["vm"][2].encode()), 1), st(outcome="vm-error"), _bt_source, C, None),
    ("binding-type witness: VM success", _bt_leg, (b"2\n", b"", 0), st(outcome="vm"), _bt_source, C, None),
    ("binding-type witness: wrong stdout", _bt_leg,
     (b"WRONG\n", _bt_vm[1], 1), st(outcome="vm-error"), _bt_source, C, None),
]

# R3 is exact-pin-only. The positive controls are real pinned entries; each
# negative is the same pinned source with one result field changed, or an
# unlisted source, and must stay unapproved.
R3 = "R3 lexical declarations"
R3_FORWARD = "r3/review-parameter-forward"
R3_INT_BOTH = "r3/parameter-lexical-int-error"
_src_f, _leg_f, _vm_f, _file_f = _pin(R3_FORWARD)
_src_i, _leg_i, _vm_i, _file_i = _pin(R3_INT_BOTH)
CASES += [
    ("R3 exact forward parameter pin", _leg_f, _vm_f,
     st(outcome="vm-error", path="/x/" + _file_f), _src_f, A, R3),
    ("R3 exact both-error parameter pin", _leg_i, _vm_i,
     st(outcome="vm-error", path="/x/" + _file_i), _src_i, A, R3),
    ("R3 pinned source: wrong VM stdout with same error",
     _leg_f, _edit_vm(_vm_f, stdout=_vm_f[0] + b"WRONG\n"),
     st(outcome="vm-error", path="/x/" + _file_f), _src_f, C, None),
    ("R3 pinned source: wrong VM error position",
     _leg_i, _edit_vm(_vm_i, stderr=_vm_i[1].replace(b":1:12:", b":9:9:")),
     st(outcome="vm-error", path="/x/" + _file_i), _src_i, C, None),
    ("R3 pinned source: wrong binding name",
     _leg_i, _edit_vm(_vm_i, stderr=_vm_i[1].replace(b"binding 'x'", b"binding 'y'")),
     st(outcome="vm-error", path="/x/" + _file_i), _src_i, C, None),
    ("R3 pinned source: wrong category",
     _leg_i, _edit_vm(_vm_i, stderr=_vm_i[1].replace(b"double to int", b"string to int")),
     st(outcome="vm-error", path="/x/" + _file_i), _src_i, C, None),
    ("R3 pinned source: wrong diagnostic file name",
     _leg_i, _edit_vm(_vm_i, stderr=_vm_i[1].replace(b"/" + _file_i.encode(), b"/other.f")),
     st(outcome="vm-error", path="/x/" + _file_i), _src_i, C, None),
    ("R3 mixed parameter with global same name is unpinned",
     (b"", d(3, 3, b"cannot change binding type: x"), 1),
     (b"", d(2, 3, b"cannot assign double to int binding 'x'"), 1),
     st(outcome="vm-error"), b"x := 1\nfn(f(x)) { x = 2.0\nprint(x) }\n"
     b"f(1)\nf(\"s\")\ni := 0\nwhile (i < 1) { f(2.5); i += 1 }\n", C, None),
    ("R3 unlisted source never approved",
     (b"", d(4, 3, b"cannot change binding type: z"), 1),
     (b"2\n", b"", 0), st(outcome="vm"),
     b"i := 0\nwhile (i < 1) {\ni += 1\nz := 1\nz = 2\nprint(z)\n}\n", C, None),
]

def main():
    failures = 0
    rejected = sum(1 for c in CASES if c[5] == C)
    for name, legacy, vm, stats, source, verdict, policy in CASES:
        got = vm_policies.classify(legacy, vm, stats, source)
        if got != (verdict, policy):
            failures += 1
            print(f"FAIL {name}: {got}, expected ({verdict}, {policy})")
    print(("PASS" if not failures else "FAIL") + f" vm policy negatives: {rejected} synthetic bugs rejected, "
          f"{len(CASES) - rejected} genuine shapes approved, {failures} failure(s)")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
