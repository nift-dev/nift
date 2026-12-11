#!/usr/bin/env python3
"""Exact R3 binding-type diagnostic witnesses (former-replay calls-6).

The R3 lexical contract makes these loop/callee binding-type failures runtime
errors. Legacy reports the prepared call site with bare-name wording; the VM
reports the assignment with typed wording. Approval is by exact source hash and
exact legacy/VM stdout, exit and (path-insensitive) error line/column/message.
No general wording rule is allowed.
"""
import hashlib
import re

WITNESSES = {'c387e0b9ff311c345b43d3ef15db7df27fd6e4d83083f5db18a2286fc18691fb': {'source': 'fn(id(q)) { return q }\nfn(id2(p, q)) { return q }\nfn(loud(x)) { print("loud")\nreturn x }\nfn(mk()) { return [1, 2, 3] }\nfn(c1(x)) { if (x == 0) { return 1 / x }\nreturn c1(x - 1) + 1 }\nfn(c2(x)) { return id(10 / x) }\nfn(c3(a, i)) { return a[i] }\nfn(c4(x)) { y := x\ny = y + 0.5\nreturn y }\nfn(c5(x)) { k := 0\nwhile (k < x) { k += 1 }\nreturn 10 / k }\nfn(c6(d)) { if (d == 0) { return 0 }\nreturn c6(d - 1) + 1 }\nfn(c7(v)) { return v.length() }\nz := 0\nh := 5.5\narr := [1, 2]\no := {"k": 1, "s": "t"}\nbig := 2000000000 * 2000000000\nk5 := 5\nneg := -1\nfr := 0.5\ntwo := 2.0\nn := 7\ng := 2.5\nw := 9007199254740991\nv2 := 0\nks := "zz"\nprint("before")\ni0 := 0\nwhile (i0 < 1) {\ni0 += 1\nprint(c4(n))\n}\nprint("after")\n', 'legacy': (37, 7, 'cannot change binding type: y'), 'vm': (11, 1, "cannot assign double to int binding 'y'"), 'legacy_out': 'before\n', 'vm_out': 'before\n', 'legacy_rc': 1, 'vm_rc': 1}, '3472788b507a1700d8756940047e6913522c74f6e29e9779ebc11073f776b173': {'source': 'fn(id(q)) { return q }\nfn(id2(p, q)) { return q }\nfn(loud(x)) { print("loud")\nreturn x }\nfn(mk()) { return [1, 2, 3] }\nfn(c1(x)) { if (x == 0) { return 1 / x }\nreturn c1(x - 1) + 1 }\nfn(c2(x)) { return id(10 / x) }\nfn(c3(a, i)) { return a[i] }\nfn(c4(x)) { y := x\ny = y + 0.5\nreturn y }\nfn(c5(x)) { k := 0\nwhile (k < x) { k += 1 }\nreturn 10 / k }\nfn(c6(d)) { if (d == 0) { return 0 }\nreturn c6(d - 1) + 1 }\nfn(c7(v)) { return v.length() }\nfn(w0()) {\nz := 0\nh := 5.5\narr := [1, 2]\no := {"k": 1, "s": "t"}\nbig := 2000000000 * 2000000000\nk5 := 5\nneg := -1\nfr := 0.5\ntwo := 2.0\nn := 7\ng := 2.5\nw := 9007199254740991\nv2 := 0\nks := "zz"\nprint(c4(n))\nreturn 7\n}\nprint("before")\ni0 := 0\nwhile (i0 < 1) { i0 += 1\nprint(w0()) }\nprint("after")\n', 'legacy': (34, 7, 'cannot change binding type: y'), 'vm': (11, 1, "cannot assign double to int binding 'y'"), 'legacy_out': 'before\n', 'vm_out': 'before\n', 'legacy_rc': 1, 'vm_rc': 1}, '4c0067140e578ea0f2c724f60cb15263542cc5d2e289c8d57103fa5e5c1c8ecd': {'source': 'fn(id(q)) { return q }\nfn(id2(p, q)) { return q }\nfn(loud(x)) { print("loud")\nreturn x }\nfn(mk()) { return [1, 2, 3] }\nfn(c1(x)) { if (x == 0) { return 1 / x }\nreturn c1(x - 1) + 1 }\nfn(c2(x)) { return id(10 / x) }\nfn(c3(a, i)) { return a[i] }\nfn(c4(x)) { y := x\ny = y + 0.5\nreturn y }\nfn(c5(x)) { k := 0\nwhile (k < x) { k += 1 }\nreturn 10 / k }\nfn(c6(d)) { if (d == 0) { return 0 }\nreturn c6(d - 1) + 1 }\nfn(c7(v)) { return v.length() }\nfn(w0()) {\nz := 0\nh := 5.5\narr := [1, 2]\no := {"k": 1, "s": "t"}\nbig := 2000000000 * 2000000000\nk5 := 5\nneg := -1\nfr := 0.5\ntwo := 2.0\nn := 7\ng := 2.5\nw := 9007199254740991\nv2 := 0\nks := "zz"\nj0 := 0\nwhile (j0 < 1) {\nj0 += 1\nprint(c4(n))\n}\nreturn 7\n}\nprint("before")\nprint(w0())\n', 'legacy': (37, 7, 'cannot change binding type: y'), 'vm': (11, 1, "cannot assign double to int binding 'y'"), 'legacy_out': 'before\n', 'vm_out': 'before\n', 'legacy_rc': 1, 'vm_rc': 1}, '1d0bddcdf25ece820bca2019320dec6c470d20033ecb81dbd33e895b71e77531': {'source': 'fn(id(q)) { return q }\nfn(id2(p, q)) { return q }\nfn(loud(x)) { print("loud")\nreturn x }\nfn(mk()) { return [1, 2, 3] }\nfn(c1(x)) { if (x == 0) { return 1 / x }\nreturn c1(x - 1) + 1 }\nfn(c2(x)) { return id(10 / x) }\nfn(c3(a, i)) { return a[i] }\nfn(c4(x)) { y := x\ny = y + 0.5\nreturn y }\nfn(c5(x)) { k := 0\nwhile (k < x) { k += 1 }\nreturn 10 / k }\nfn(c6(d)) { if (d == 0) { return 0 }\nreturn c6(d - 1) + 1 }\nfn(c7(v)) { return v.length() }\nfn(w0()) {\nz := 0\nh := 5.5\narr := [1, 2]\no := {"k": 1, "s": "t"}\nbig := 2000000000 * 2000000000\nk5 := 5\nneg := -1\nfr := 0.5\ntwo := 2.0\nn := 7\ng := 2.5\nw := 9007199254740991\nv2 := 0\nks := "zz"\nprint(c4(n))\nreturn 7\n}\nfn(w1()) {\nreturn w0()\n}\nprint("before")\ni0 := 0\nwhile (i0 < 1) { i0 += 1\nprint(w1()) }\n', 'legacy': (34, 7, 'cannot change binding type: y'), 'vm': (11, 1, "cannot assign double to int binding 'y'"), 'legacy_out': 'before\n', 'vm_out': 'before\n', 'legacy_rc': 1, 'vm_rc': 1}}

_ERROR = re.compile(rb"^error: [^\n:]+:(\d+):(\d+): ([^\n]*)\n$")


def _diag(stderr):
    match = _ERROR.match(stderr)
    if not match:
        return None
    return (int(match.group(1)), int(match.group(2)), match.group(3).decode())


def match(source, legacy, vm, st):
    if not source or (st or {}).get("outcome") != "vm-error":
        return False
    witness = WITNESSES.get(hashlib.sha256(source if isinstance(source, bytes) else source.encode()).hexdigest())
    if witness is None or legacy[2] != 1 or vm[2] != 1:
        return False
    return (legacy[0].decode() == witness["legacy_out"] and vm[0].decode() == witness["vm_out"]
            and _diag(legacy[1]) == witness["legacy"] and _diag(vm[1]) == witness["vm"])
