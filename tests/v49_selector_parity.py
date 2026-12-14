#!/usr/bin/env python3
"""Selector value/capture/location and error contracts, with optional A/B oracle."""
import json
import os
from pathlib import Path
import subprocess
import tempfile

from v410_oracle_paths import fixture_root_aliases, normalize_fixture_paths

binary = str(Path(os.environ.get('NIFT', './nift')).resolve())
baseline = os.environ.get('NIFT_BASELINE')
cases = [
 ('numeric map', 'print([3,1,2].map(x => x).stringify())', '[3,1,2]\n'),
 ('numeric sort', 'print([3,1,2].sort_by(x => x).stringify())', '[1,2,3]\n'),
 ('string sort', 'print(["b","a"].sort_by(x => x).stringify())', '["a","b"]\n'),
 ('mixed identity', 'print([null,true,"x",[1],{"a":2}].map(x => x).stringify())', '[null,true,"x",[1],{"a":2}]\n'),
 ('exact scalar', 'f := x => x\nprint(f(9007199254740993))', '9007199254740993\n'),
 ('parameter shadows capture', 'x := 99\nf := x => x\nprint(f(3)); print(x)', '3\n99\n'),
 ('mutable scalar capture', 'v := 2\nf := x => v\nv = 7\nprint([1,2].map(f).stringify())', '[7,7]\n'),
 ('returned callable', 'fn(mk()) { return x => x }\nf := mk(); print(f(4))', '4\n'),
 ('nested identity', 'f := x => x\ng := y => f(y)\nprint([1,2].map(g).stringify())', '[1,2]\n'),
 ('identity reference', 'a := [2]\nf := x => x\ny := f(a[0]); a[0] = 9; print(y)', '2\n'),
 ('captured location realloc', 'a := [3]\nfor(x : a) { f := y => x; a.push(4); print(f(0)) }', '3\n'),
 ('named precedence', 'fn(x()) { return 8 }\nf := x => x\nprint(type(f(3)))', 'int\n'),
 ('argument side effect', 'n := 1\nf := x => x\nprint(f(n++)); print(n)', '1\n2\n'),
 ('escaped captures', 'fn(mk(v)) { return x => v }\na := mk(2); b := mk(8); print(a(0)); print(b(0))', '2\n8\n'),
 ('scalar index', 'a := [4,2,9]\nprint([2,0,1].map(x => a[x]).stringify())', '[9,4,2]\n'),
 ('parameter index', 'print([[3],[1]].sort_by(x => x[0]).stringify())', '[[1],[3]]\n'),
 ('dynamic index', 'i := 0\nf := x => x[i]\nprint(f([2,7])); i = 1; print(f([2,7]))', '2\n7\n'),
 ('indexed aggregate result', 'f := x => x[0]\nprint(f([[2,3]]).stringify())', '[2,3]\n'),
 ('indexed captured mutation', 'a := [2,7]\nf := x => a[x]\nprint(f(0)); a[0] = 9; a.push(4); print(f(0)); print(f(2))', '2\n9\n4\n'),
 ('indexed argument order', 'i := 0\nf := x => x[i]\nprint(f([8,9])); i += 1; print(f([8,9]))', '8\n9\n'),
 ('indexed object fallback', 'f := x => x["a"]\nprint(f({"a":3}))', '3\n'),
 ('indexed returned location', 'a := [[1]]\nf := x => x[0]\nb := f(a); a.push([9]); b.push(2); print(a.stringify())', '[[1],[9]]\n'),
 ('indexed root shadowing', 'a := [9]\nf := a => a[0]\nprint(f([3])); print(a[0])', '3\n9\n'),
 ('indexed type transition', 'a := [3]\nf := x => a[x]\nprint(f(0)); a = [7]; print(f(0))', '3\n7\n'),
 ('mapped aggregate independence', 'a := [[1],[2]]\nb := a.map(x => x); b[0][0] = 3; print(a.stringify()); print(b.stringify())', '[[1],[2]]\n[[3],[2]]\n'),
 ('mapped returned callbacks', 'fn(mk(v)) { return x => v }\na := [2,7].map(x => mk(x)); f := a[0]; g := a[1]; print(f(0)); print(g(0))', '2\n7\n'),
 ('filter aggregate independence', 'a := [[1],[2]]\nb := a.filter(x => true); b[0][0] = 3; print(a.stringify()); print(b.stringify())', '[[1],[2]]\n[[3],[2]]\n'),
 ('group order', 'print([3,1,3].group_by(x => x).stringify())', '{"3":[3,3],"1":[1]}\n'),
 ('group rendered collision', 'print([1,"1",true,"true"].group_by(x => x).stringify())', '{"1":[1,"1"],"true":[true,"true"]}\n'),
 ('group aggregate independence', 'a := [{"k":1},{"k":2}]\nb := a.group_by(x => x.k); b["1"][0]["k"] = 3; print(a.stringify()); print(b.stringify())', '[{"k":1},{"k":2}]\n{"1":[{"k":3}],"2":[{"k":2}]}\n'),
 ('group callback effects', 'n := 0\nfn(k(x)) { n += 1; return n % 2 }\nprint([5,6,7].group_by(k).stringify()); print(n)', '{"1":[5,7],"0":[6]}\n3\n'),
 ('numeric member', 'print([{"v":3},{"v":1}].map(x => x.v).stringify())', '[3,1]\n'),
 ('exact member', 'f := x => x.v\nprint(f({"v":9007199254740993}))', '9007199254740993\n'),
 ('member arithmetic', 'print([{"v":3},{"v":1}].map(x => x.v % 2).stringify())', '[1,1]\n'),
 ('member capture rebinding', 'a := {"v":2}\nf := x => a.v\nprint(f(0)); a = {"v":7}; print(f(0))', '2\n7\n'),
 ('member parameter shadow', 'a := {"v":9}\nf := a => a.v\nprint(f({"v":3})); print(a.v)', '3\n9\n'),
 ('member type fallback', 'f := x => x.v\nprint(f({"v":"s"})); print(f({"v":true})); print(f({"v":3}))', 's\ntrue\n3\n'),
 ('member aggregate independence', 'a := {"v":[1]}\nf := x => x.v\nb := f(a); b.push(2); print(a.stringify()); print(b.stringify())', '{"v":[1]}\n[1,2]\n'),
 ('sort aggregate independence', 'a := [{"v":3},{"v":1}]\nb := a.sort_by(x => x.v); b[0]["v"] = 9; print(a.stringify()); print(b.stringify())', '[{"v":3},{"v":1}]\n[{"v":9},{"v":3}]\n'),
 ('sort stable ties', 'print([{"v":1,"id":2},{"v":1,"id":3},{"v":0,"id":4}].sort_by(x => x.v).stringify())', '[{"v":0,"id":4},{"v":1,"id":2},{"v":1,"id":3}]\n'),
 ('member captured growth', 'a := {"v":2}\nf := x => a.v\nprint(f(0)); a["v"] = 7; a["more"] = 3; print(f(0))', '2\n7\n'),
 ('member exact comparison', 'f := x => x.v == 9007199254740993\nprint(f({"v":9007199254740993})); print(f({"v":9007199254740992}))', 'true\nfalse\n'),
 ('member zero division', 'f := x => x.v / 0\nprint(f({"v":3}))', None),
 ('member zero modulo', 'f := x => x.v % 0\nprint(f({"v":3}))', None),
 ('member missing operand', 'f := x => x.v + missing\nprint(f({"v":3}))', None),
 ('member missing arithmetic', 'f := x => x.missing + 1\nprint(f({"v":3}))', None),
 ('missing member', 'f := x => x.missing\nprint(f({"v":3}))', None),
 ('null member', 'f := x => x.v\nprint(f(null))', None),
 ('bare nested-array argument alias', 'fn(add(x)) { x.push(9) }\na := [[1]]\nfor(row : a) { add(row) }\nprint(a.stringify())', '[[1,9]]\n'),
 ('bare nested-object argument alias', 'fn(change(x)) { x["v"] = 9 }\na := [{"v":1}]\nfor(row : a) { change(row) }\nprint(a.stringify())', '[{"v":9}]\n'),
 ('bare ordinary aggregate remains a value', 'fn(add(x)) { x.push(9) }\na := [1]\nadd(a); print(a.stringify())', '[1]\n'),
 ('member iteration snapshot growth', 'a := [{"v":2}]\nfor(row : a) { f := x => row.v; row["v"] = 7; a.push({"v":9}); print(f(0)) }', '2\n'),
 ('negative index', 'f := x => x[-1]\nprint(f([2,7]))', None),
 ('live element argument', 'a := [[1]]\nfn(id(x)) { return x }\nb := id(a[0])\na[0] = [9]\nprint(b.stringify())', '[9]\n'),
 ('effectful Boolean index', 'fn(key()) { print("key"); return true }\nf := x => x[key()]\nprint(f([1]))', None),
 ('index type error', 'f := x => x[true]\nprint(f([2]))', None),
 ('missing capture', 'f := x => unknown_name\nprint(f(1))', None),
 ('arity error', 'f := x => x\nprint(f())', None),
 ('bounds error', 'f := x => x[99]\nprint(f([1]))', None),
 ('wrapped null index', 'f := x => x[0]\ng := y => f(y)\nprint(g(null))', None),
 ('null indexed', 'f := x => x[0]\nprint(f(null))', None),
]
# B5: stored and returned arrays/objects share references. Iteration
# snapshots membership, so mutation of an existing member remains visible.
sharing_output = {
 'indexed returned location': '[[1,2],[9]]\n',
 'mapped aggregate independence': '[[3],[2]]\n[[3],[2]]\n',
 'filter aggregate independence': '[[3],[2]]\n[[3],[2]]\n',
 'group aggregate independence': '[{"k":3},{"k":2}]\n{"1":[{"k":3}],"2":[{"k":2}]}\n',
 'member aggregate independence': '{"v":[1,2]}\n[1,2]\n',
 'sort aggregate independence': '[{"v":3},{"v":9}]\n[{"v":9},{"v":3}]\n',
 'bare ordinary aggregate remains a value': '[1,9]\n',
 'member iteration snapshot growth': '7\n',
}

# D-182. Keep the historical bare-read result independently executable.
lexical_cases = [
 ('local callable shadow', 'fn(x()) { return 8 }\nx := () => 3\ng := x; print(g()); print(x())', '3\n3\n'),
 ('lambda parameter call', 'fn(x()) { return 8 }\nf := x => x()\ng := () => 3\nprint(f(g))', '3\n'),
 ('named parameter shadow', 'fn(x()) { return 8 }\nfn(run_it(x)) { return x }\nprint(run_it(3))', '3\n'),
 ('interpolated lexical call', 'fn(x()) { return [1] }\nx := () => 8\nprint("v=$[x()]")', 'v=8\n'),
 ('shadowed async declaration', 'fn[async](x()) { return 8 }\nx := () => 3\nprint(type(x)); print(x())',
  'function\n3\n'),
 ('named function fallback', 'fn(x()) { return 8 }\nf := y => x()\nprint(f(3))', '8\n'),
 ('local argument order', 'fn(x()) { return 8 }\nn := 0\nfn(arg()) { n += 1; return n }\nx := (a,b) => a*10+b\nprint(x(arg(),arg())); print(n)', '12\n2\n'),
 ('non-callable local shadow', 'fn(x()) { return 8 }\nfn(arg()) { print("argument"); return 1 }\nx := 3\nprint(x(arg()))', None),
]

errors = {
 'non-callable local shadow': 'selector.f:4:7: undefined callable: x',
 'member zero division': 'division by zero',
 'member zero modulo': 'modulo by zero',
 'member missing operand': 'unknown value or malformed expression: missing',
 'member missing arithmetic': 'value has no member: missing',
 'missing member': 'value has no member: missing',
 'null member': 'value has no member: v',
 'negative index': "JSON array indices must be non-negative integers in 'x[-1]'",
 'effectful Boolean index': 'selector.f:2:11: not compiled for the VM (type:index)',
 'index type error': "JSON array indices must be non-negative integers in 'x[true]'",
 'missing capture': 'unknown value or malformed expression: unknown_name',
 'arity error': 'lambda argument count mismatch',
 'bounds error': "JSON array index 99 is out of range in 'x[99]'",
 'wrapped null index': 'selector.f:1:11: not compiled for the VM (type:index)',
 'null indexed': 'invalid index',
}
location_prefix = 'a := [[1],[2],[3]]\nfn(id(x)) { return x }\nb := id(a[1])\n'
location_cases = [
 ('replace-slot', 'a[1]=[9]; print(b.stringify())\n',
  0, '[9]\n', ''),
 ('rebind-root', 'saved:=a; a=[[7],[8]]; print(b.stringify()); print(saved.stringify())\n',
  0, '[8]\n[[1],[2],[3]]\n', ''),
 ('clear-root', 'a.clear(); print(b.stringify())\n',
  1, '', 'error: <root>/p.f:4:18: reference target no longer exists: b\n'),
 ('remove-earlier-slot', 'a.remove(0); print(b.stringify())\n',
  0, '[3]\n', ''),
 ('rebind-returned-alias', 'b=[9]; print(a.stringify()); print(b.stringify())\n',
  0, '[[1],[2],[3]]\n[9]\n', ''),
 ('root-survives-frame', 'fn(outer()){ a:=[[4]]; return id(a[0]) }; c:=outer();print(c.stringify())\n',
  0, '[4]\n', ''),
 ('evaluate-index-once', 'i:=1; c:=id(a[i]); i=0; print(c.stringify())\n',
  0, '[2]\n', ''),
]
keyed_prefix = 'a := {"target":{"k":[1]}}\nfn(id(x)) { return x }\nb := id(a["target"])\n'
keyed_location_cases = [
 ('replace-key', keyed_prefix + 'a["target"]={"k":[9]}; print(b.stringify())\n',
  0, '{"k":[9]}\n', ''),
 ('rebind-object', keyed_prefix + 'a={"target":{"k":[8]}}; print(b.stringify())\n',
  0, '{"k":[8]}\n', ''),
 ('computed-key-retained', 'a := {"target":[1],"other":[2]}\nfn(id(x)) { return x }\n'
  'key := "target"; b := id(a[key]); key = "other"; a["target"]=[9]; print(b.stringify())\n',
  0, '[9]\n', ''),
 ('computed-key-effects-in-order', 'a := {"target":[1]}\nfn(id(x)) { return x }\n'
  'fn(left()){ print("left"); return "tar" }\nfn(right()){ print("right"); return "get" }\n'
  'b := id(a[left()+right()]); a["target"]=[9]; print(b.stringify())\n',
  0, 'left\nright\n[9]\n', ''),
 ('computed-missing-key-after-effect', 'a := {"target":[1]}\nfn(id(x)) { return x }\n'
  'fn(pick()){ print("pick"); return "absent" }\nb:=id(a[pick()]); print(b.stringify())\n',
  1, 'pick\n', "error: <root>/p.f:4:7: JSON object has no key 'absent'\n"),
 ('write-computed-index-in-projected-child',
  'a := {"target":{"k":[1,2]}}\nfn(id(x)) { return x }\n'
  'fn(pick()) { print("key"); return "target" }\no := id(a[pick()]); v := o["k"]\ni := 0\n'
  'change := () => { print("value"); i=1; return 9 }\n'
  'v[i] = change()\nprint(a.target.k.stringify())\n',
  0, 'key\nvalue\n[1,9]\n', ''),
 ('write-detached-projected-child', 'a := {"target":{"k":[1,2]}}\nfn(id(x)) { return x }\n'
  'o := id(a["target"]); v := o["k"]\nv = [7,8]\ni := 1\nv[i] = 9\n'
  'print(a.target.k.stringify())\nprint(v.stringify())\n',
  0, '[1,2]\n[7,9]\n', ''),
 ('project-keyed-child', keyed_prefix +
  'child:=b["k"]\n' +
  ''.join(f'a["other{i}"]={{"k":[8]}}\n' for i in range(12)) +
  'child.push(2); print(a.target.k.stringify())\n',
  0, '[1,2]\n', ''),
 ('missing-key-after-rebind', keyed_prefix + 'a={}; print(b.stringify())\n',
  1, '', 'error: <root>/p.f:4:13: reference target no longer exists: b\n'),
 ('missing-key-at-call', 'a := {"target":{"k":[1]}}\nfn(id(x)) { return x }\na={}\n'
  'b := id(   a["target"])\nprint(b.stringify())\n',
  1, '', "error: <root>/p.f:4:11: JSON object has no key 'target'\n"),
 ('missing-key-at-lambda-call', 'a := {"target":{"k":[1]}}\nf := x => x\na={}\n'
  'b := f(a["target"])\nprint(b.stringify())\n',
  1, '', "error: <root>/p.f:4:8: JSON object has no key 'target'\n"),
 ('detach-keyed-alias', keyed_prefix +
  'b={"k":[7]}; a["target"]={"k":[9]}; print(b.stringify()); print(a.stringify())\n',
  0, '{"k":[7]}\n{"target":{"k":[9]}}\n', ''),
 ('object-root-survives-frame', 'fn(id(x)) { return x }\n'
  'fn(outer()){ a:={"target":{"k":[4]}}; return id(a["target"]) }; c:=outer();print(c.stringify())\n',
  0, '{"k":[4]}\n', ''),
]
lambda_location_cases = [
 ('identity lambda sees the replacement',
  'a := [[1]]\nf := x => x\nb := f(a[0])\na[0] = [9]\nprint(b.stringify())\n', 0, '[9]\n', ''),
 ('capture lambda sees the replacement',
  'a := [[1]]\nf := () => a[0]\nb := f()\na[0] = [9]\nprint(b.stringify())\n', 0, '[9]\n', ''),
 ('identity lambda follows root rebinding',
  'a := [[1]]\nf := x => x\nb := f(a[0])\na = [[7]]\nprint(b.stringify())\n', 0, '[7]\n', ''),
 ('identity lambda mutates the replacement child',
  'a := [[1]]\nf := x => x\nb := f(a[0])\na[0] = [9]\nb.push(3)\nprint(a.stringify())\n',
  0, '[[9,3]]\n', ''),
 ('capture lambda mutator reports a missing target',
  'a := [[1]]\nf := () => a[0]\nb := f()\na.clear()\nb.push(3)\n', 1, '',
  'error: <root>/p.f:5:1: reference target no longer exists: b\n'),
 ('capture lambda reports a missing live target',
  'a := [[1]]\nf := () => a[0]\nb := f()\na.clear()\nprint(b.stringify())\n', 1, '',
  'error: <root>/p.f:5:7: reference target no longer exists: b\n'),
 ('capture lambda checks the index at invocation',
  'a:=[[1]];f:=()=>a[0];a.clear();b:=f();print(b.stringify())\n', 1, '',
  "error: <root>/p.f:1:35: lambda body error: JSON array index 0 is out of range in 'a[0]'\n"),
]
forward_location_cases = [
 ('forwarded slot replacement',
  'a:=[[1]];b:=a[0];c:=b;a[0]=[9];print(c.stringify())\n', 0, '[9]\n', ''),
 ('reassigning source leaves forwarded alias live',
  'a:=[[1]];b:=a[0];c:=b;b=[8];a[0]=[9];print(c.stringify());print(b.stringify())\n',
  0, '[9]\n[8]\n', ''),
 ('forwarding a detached source copies its current array',
  'a:=[[1]];b:=a[0];b=[8];c:=b;a[0]=[9];print(c.stringify())\n', 0, '[8]\n', ''),
 ('reassigning the forwarded alias detaches only that alias',
  'a:=[[1]];b:=a[0];c:=b;c=[8];a[0]=[9];print(b.stringify());print(c.stringify())\n',
  0, '[9]\n[8]\n', ''),
 ('forwarding checks a vanished slot at the source read',
  'a:=[[1]];b:=a[0];a.clear();c:=b;print(c.stringify())\n', 1, '',
  'error: <root>/p.f:1:31: reference target no longer exists: b\n'),
]
call_forward_location_cases = [
 ('local identity lambda forwards replacement',
  'a:=[[1]];b:=a[0];f:=x=>x;c:=f(b);a[0]=[9];print(c.stringify())\n', 0, '[9]\n', ''),
 ('named identity forwards replacement',
  'fn(id(x)){return x};a:=[[1]];b:=a[0];c:=id(b);a[0]=[9];print(c.stringify())\n', 0, '[9]\n', ''),
 ('named identity forwarding preserves independent detachment',
  'fn(id(x)){return x};a:=[[1]];b:=a[0];c:=id(b);b=[8];a[0]=[9];print(c.stringify());print(b.stringify())\n',
  0, '[9]\n[8]\n', ''),
 ('named identity can forward a detached value',
  'fn(id(x)){return x};a:=[[1]];b:=a[0];b=[8];c:=id(b);a[0]=[9];print(c.stringify())\n', 0, '[8]\n', ''),
 ('named identity rejects a vanished source before the call',
  'fn(id(x)){return x};a:=[[1]];b:=a[0];a.clear();c:=id(b);print(c.stringify())\n', 1, '',
  'error: <root>/p.f:1:54: reference target no longer exists: b\n'),
]
entry_and_object_cases = [
 ('strict-json-object-escapes',
  'print("before")\no := {"k":"s\\ntext","tab":"tab\\t","unicode":"\\u0041","quote":"x\\"y"}\n'
  'print(o.stringify()); print("after")\n',
  0, 'before\n{"k":"s\\ntext","tab":"tab\\t","unicode":"A","quote":"x\\"y"}\nafter\n', ''),
 ('bytes-member-unsigned-and-bounds',
  'o := {"k":bytes([0,128,255])}\nprint(o.k[2]); print(o.k[3])\n', 1, '255\n',
  "error: <root>/p.f:2:22: bytes index 3 is out of range in 'o.k[3]'\n"),
 ('bytes-member-fractional-key', 'o := {"k":bytes([1])}\nprint(o.k[0.5])\n', 1, '',
  "error: <root>/p.f:2:7: bytes indices must be non-negative integers in 'o.k[0.5]'\n"),
 ('null-script-member-reached', 'o := null\nprint("before")\nprint(o.k)\n',
  1, 'before\n', 'error: <root>/p.f:3:7: value has no member: k\n'),
 ('null-script-index-reached', 'o := null\nprint("before")\nprint(o["k"])\n',
  1, 'before\n', 'error: <root>/p.f:3:7: invalid index\n'),
 ('const-object-cannot-rebind', 'const o := {"k":1}\n'
  'fn(make()) { print("rhs"); return {"k":2} }\nprint("before")\no = make()\n',
  1, 'before\n', 'error: <root>/p.f:4:1: cannot assign to const binding: o\n'),
 ('const-object-read', 'const o := {"k":1}\nprint(o.k)\n', 0, '1\n', ''),
 ('scalar-live-location-after-shift-and-insert',
  'a := [{"k":1},{"k":2}]\nfn(id(x)) { return x }\n'
  'o := id(a[0]); a.remove(0); print(o.k); a.insert(0,{"k":9}); print(o.k)\n',
  0, '2\n9\n', ''),
 ('scalar-live-location-after-delete',
  'a := [{"k":1}]\nfn(id(x)) { return x }\no := id(a[0]); a.clear(); print(o.k)\n',
  1, '', 'error: <root>/p.f:3:33: reference target no longer exists: o.k\n'),
 ('sole-local-declaration-mapper',
  'f := x => { q := 7 }\nprint(f(1))\nprint([1,2].map(f).stringify())\n',
  0, 'null\n[7,7]\n', ''),
 ('duplicate-local-declaration-mapper',
  'print("before")\nf := x => { x := 7 }\nprint([1].map(f).stringify())\n',
  1, 'before\n', 'error: <root>/p.f:2:13: lambda body error: binding already declared in this scope: x\n'),
 ('invalid-object-member-mapper-empty',
  'const rows := [{"v":3}]\nfor(row : rows) {\n f := x => row.v = x\n'
  ' print([].map(f).stringify()); break\n}\n',
  0, '[]\n', ''),
 ('invalid-object-member-mapper-reached',
  'const rows := [{"v":3}]\nfor(row : rows) {\n f := x => row.v = x\n'
  ' print("before")\n try { print([1].map(f).stringify()) } catch(e) { print("caught") }\n break\n}\n',
  1, 'before\n',
  'error: <root>/p.f:3:12: lambda body error: member assignment requires a struct instance: row\n'),
 ('const-root-read-only-mapper',
  'const rows := [{"v":3}]; for(row : rows) { f := x => row.v + x; '
  'print([1].map(f).stringify()); break }\nprint(rows.stringify())\n',
  0, '[4]\n[{"v":3}]\n', ''),
 ('empty map never enters a duplicate capture declaration',
  'v:=7; f:=x=>{v:=8; return v}; print([].map(f).stringify())\n', 0, '[]\n', ''),
 ('an object-valued slot remains live through identity',
  'a := [{"k":[1]}]\nfn(id(x)) { return x }\n'
  'o := id(a[0]); a[0] = {"k":[9]}; print(o.stringify())\n', 0, '{"k":[9]}\n', ''),
]
width_oracle = Path(__file__).with_name('data') / 'v410-callback-overlay.json'
entry_and_object_cases.extend(
 (case['name'], case['source'] + '\n', case['exit'], case['stdout'], case['stderr'])
 for case in json.loads(width_oracle.read_text(encoding='utf-8'))['cases']
 if case['name'] in {'map-width', 'filter-width', 'group_by-width'}
)
object_oracle = Path(__file__).with_name('v410_object_member_cases.json')
entry_and_object_cases.extend(
 (case['name'], case['source'] + '\n', case['exit'], case['stdout'], case['stderr'])
 for case in json.loads(object_oracle.read_text(encoding='utf-8'))['cases']
 if case['name'] == 'marked-bytes' or case['name'].startswith('value-string-')
)
with tempfile.TemporaryDirectory() as directory:
 path = Path(directory) / 'selector.f'
 for name,source,expected in lexical_cases + cases:
  path.write_text(source+'\n',encoding='utf-8')
  candidate = subprocess.run([binary,str(path)],capture_output=True,text=True,encoding="utf-8")
  if name in ('named precedence', 'live element argument') or name in sharing_output:
   legacy_expected = 'function\n' if name == 'named precedence' else expected
   legacy = subprocess.run([binary,str(path)],capture_output=True,text=True,encoding="utf-8",
                           env=dict(os.environ, NIFT_VM='0'))
   if (legacy.returncode,legacy.stdout,legacy.stderr) != (0,legacy_expected,''):
    raise SystemExit(f'FAIL historical {name}: {legacy}')
   expected = sharing_output.get(name, expected)
  elif baseline and (name,source,expected) not in lexical_cases:
   original = subprocess.run([str(Path(baseline).resolve()),str(path)],capture_output=True,text=True,encoding="utf-8")
   if (candidate.returncode,candidate.stdout,candidate.stderr) != (original.returncode,original.stdout,original.stderr):
    raise SystemExit(f'FAIL A/B {name}: {candidate} != {original}')
  if name == 'null indexed':
   legacy = subprocess.run([binary,str(path)],capture_output=True,text=True,encoding="utf-8",
                           env=dict(os.environ, NIFT_VM='0'))
   if (candidate.returncode,candidate.stdout,candidate.stderr) != (legacy.returncode,legacy.stdout,legacy.stderr):
    raise SystemExit(f'FAIL null-index diagnostic location: {candidate} != {legacy}')
  if name == 'non-callable local shadow' and (candidate.returncode != 1 or candidate.stdout != 'argument\n'):
   raise SystemExit(f'FAIL argument evaluation before non-callable error: {candidate}')
  if name == 'effectful Boolean index' and (candidate.stdout or 'the program was not executed' not in candidate.stderr):
   raise SystemExit(f'FAIL effectful index must refuse before execution: {candidate}')
  if expected is None and (candidate.returncode == 0 or errors[name] not in candidate.stderr):
   raise SystemExit(f'FAIL error contract {name}: {candidate}')
  if expected is not None and (candidate.returncode or candidate.stdout != expected):
   raise SystemExit(f'FAIL {name}: {candidate.stdout!r} {candidate.stderr}')
 path = Path(directory) / 'p.f'
 aliases = fixture_root_aliases(path.parent)
 witnesses = [(name, location_prefix + tail, code, output, error)
              for name, tail, code, output, error in location_cases]
 for name, source, code, output, error in (
     witnesses + keyed_location_cases + lambda_location_cases + forward_location_cases +
     call_forward_location_cases + entry_and_object_cases):
  path.write_text(source, encoding='utf-8')
  for mode in ('0', 'require'):
   result = subprocess.run([binary, str(path)], capture_output=True, text=True, encoding='utf-8',
                           env=dict(os.environ, NIFT_VM=mode))
   diagnostic = normalize_fixture_paths(result.stderr, aliases)
   if (result.returncode, result.stdout, diagnostic) != (code, output, error.replace('<root>', '<ORACLE_ROOT>')):
    raise SystemExit(f'FAIL live location {name}, mode {mode}: {result}')
 # A bare alias can propagate a location in legacy. Keep unsupported
 # propagation forms out of the VM before the marker or mutation can run.
 for escape in ('c := b', 'c := id(b)'):
  path.write_text(location_prefix + f'print("marker"); {escape}; a[1] = [9]; print(c.stringify())\n',
                  encoding='utf-8')
  result = subprocess.run([binary, str(path)], capture_output=True, text=True, encoding='utf-8',
                          env=dict(os.environ, NIFT_VM='require'))
  if (result.returncode != 1 or result.stdout or
      'p.f:3:6: not compiled for the VM (alias-argument)' not in result.stderr or
      'the program was not executed' not in result.stderr):
   raise SystemExit(f'FAIL indexed location propagation must refuse before execution: {result}')
 for source, reason in (
  ('v:=7; f:=x=>{fresh:=8; return fresh}; print([1].map(f).stringify())', 'method:map'),
  ('a:=[{"k":[1]}];fn(id(x)){return x};o:=id(a[0]);v:=o["k"];a[0]={"k":[9]};print(v.stringify())',
   'alias-argument'),
 ):
  path.write_text(source+'\n', encoding='utf-8')
  result = subprocess.run([binary, str(path)], capture_output=True, text=True, encoding='utf-8',
                          env=dict(os.environ, NIFT_VM='require'))
  if (result.returncode != 1 or result.stdout or f'not compiled for the VM ({reason})' not in result.stderr or
      'the program was not executed' not in result.stderr):
   raise SystemExit(f'FAIL bounded callback or object-location admission: {result}')
 # A projected child cannot be materialized if its parent can be replaced.
 path.write_text(keyed_prefix + 'print("marker"); child:=b["k"]; '
                 'a["target"]={"k":[9]}; child.push(2); print(b.k.stringify())\n', encoding='utf-8')
 refusal = subprocess.run([binary, str(path)], capture_output=True, text=True, encoding='utf-8',
                          env=dict(os.environ, NIFT_VM='require'))
 if (refusal.returncode != 1 or refusal.stdout or '(alias-argument)' not in refusal.stderr or
     'the program was not executed' not in refusal.stderr):
  raise SystemExit(f'FAIL replaceable keyed projection must refuse before execution: {refusal}')
 # A computed key that rebinds the receiver: legacy selects the receiver before
 # evaluating the key. The VM now executes the same reached behaviour; its
 # diagnostic points at the key expression (4:9) instead of legacy's 4:8.
 path.write_text('a := {"x":[1],"y":[2]}\nfn(id(x)) { return x }\n'
                 'f := () => { a = {"x":[9],"z":[8]}; print("key"); return "z" }\n'
                 'b := id(a[f()]); print(b.stringify())\n', encoding='utf-8')
 legacy = subprocess.run([binary, str(path)], capture_output=True, text=True, encoding='utf-8',
                         env=dict(os.environ, NIFT_VM='0'))
 expected = (1, 'key\n', "error: <ORACLE_ROOT>/p.f:4:8: JSON object has no key 'z'\n")
 if (legacy.returncode, legacy.stdout, normalize_fixture_paths(legacy.stderr, aliases)) != expected:
  raise SystemExit(f'FAIL historical receiver selection before evaluating key: {legacy}')
 executed = subprocess.run([binary, str(path)], capture_output=True, text=True, encoding='utf-8',
                           env=dict(os.environ, NIFT_VM='require'))
 vm_expected = (1, 'key\n', "error: <ORACLE_ROOT>/p.f:4:9: JSON object has no key 'z'\n")
 if (executed.returncode, executed.stdout, normalize_fixture_paths(executed.stderr, aliases)) != vm_expected:
  raise SystemExit(f'FAIL receiver-changing computed key execution: {executed}')
 # Insertion can move the parent slot, so a retained child is still refused.
 path.write_text('a := [{"k":[1]}]\nfn(id(x)) { return x }\n'
                 'print("marker"); o := id(a[0]); v := o["k"]; '
                 'a.insert(0,{"k":[9]}); print(v.stringify())\n', encoding='utf-8')
 refusal = subprocess.run([binary, str(path)], capture_output=True, text=True, encoding='utf-8',
                          env=dict(os.environ, NIFT_VM='require'))
 if (refusal.returncode != 1 or refusal.stdout or '(alias-argument)' not in refusal.stderr or
     'the program was not executed' not in refusal.stderr):
  raise SystemExit(f'FAIL insertion with a retained child must refuse before execution: {refusal}')
 # The reached null-index diagnostic only admits a literal string key.
 path.write_text('o := null\nfn(key()){ print("key"); return "k" }\n'
                 'print("marker"); print(o[key()])\n', encoding='utf-8')
 refusal = subprocess.run([binary, str(path)], capture_output=True, text=True, encoding='utf-8',
                          env=dict(os.environ, NIFT_VM='require'))
 if (refusal.returncode != 1 or refusal.stdout or '(type:index)' not in refusal.stderr or
     'the program was not executed' not in refusal.stderr):
  raise SystemExit(f'FAIL effectful null index must refuse before execution: {refusal}')
 # These shapes cover the opacity guard and the R7/R9 dynamic operations.
 # Opaque legacy-runtime-error source is still refused before execution;
 # bytes indexing and dynamic element assignment now execute with legacy's
 # reached behaviour (same exit, stdout, files and normalized diagnostic).
 for source, reason, expected in (
  ('print("before")\no := {"a":"x\\q"}\nprint(o.stringify())\n',
   'opaque:legacy-runtime-error', (0, 'before\n{"a":"xq"}\n', '')),
  ('print("before")\nfn(side()){print("side");return 7}\no := {"a":"s\\ntext","b":side()}\n'
   'print(o.stringify())\n',
   'opaque:legacy-runtime-error', (0, 'before\nside\n{"a":"s\\ntext","b":7}\n', '')),
  ('print("before")\no := {"a":"s\\ntext","a":2}\nprint(o.stringify())\n',
   'opaque:legacy-runtime-error', (1, 'before\n',
    "error: <ORACLE_ROOT>/p.f:2:6: object literal: duplicate object key 'a'\n")),
  ('i:=0; while(i<1){b:=bytes([4]); print(b[-1]); i+=1}\n',
   'type:index', (1, '', 'error: <ORACLE_ROOT>/p.f:1:39: invalid index\n')),
  ('o := {"k":bytes([1])}\nprint("marker"); o["k"][0]=2; print(o.k[0])\n',
   'type:element-assignment', (1, 'marker\n',
    'error: <ORACLE_ROOT>/p.f:2:18: assignment index does not address an array or object: 0\n')),
 ):
  path.write_text(source, encoding='utf-8')
  legacy = subprocess.run([binary, str(path)], capture_output=True, text=True, encoding='utf-8',
                          env=dict(os.environ, NIFT_VM='0'))
  if (legacy.returncode, legacy.stdout, normalize_fixture_paths(legacy.stderr, aliases)) != expected:
   raise SystemExit(f'FAIL legacy JSON or bytes control: {legacy}')
  executed = subprocess.run([binary, str(path)], capture_output=True, text=True, encoding='utf-8',
                            env=dict(os.environ, NIFT_VM='require'))
  if reason == 'type:index':
   # G5: bytes indexing is admitted and reaches legacy's invalid-index error.
   if (executed.returncode, executed.stdout, normalize_fixture_paths(executed.stderr, aliases)) != expected:
    raise SystemExit(f'FAIL JSON or bytes execution parity: {executed}')
  elif (executed.returncode != 1 or executed.stdout or f'({reason})' not in executed.stderr or
        'the program was not executed' not in executed.stderr):
   raise SystemExit(f'FAIL JSON or bytes admission guard: {executed}')
 print(f'PASS {len(location_cases)} exact indexed location witnesses, '
       f'{len(keyed_location_cases)} keyed witnesses, {len(lambda_location_cases)} lambda witnesses, {len(forward_location_cases)} forwarding witnesses, '
       f'{len(call_forward_location_cases)} call forwarding witnesses, {len(entry_and_object_cases)} callback and '
       'object cases, and 13 refusal controls')
 print(f'PASS {len(cases) + len(lexical_cases)} selector/capture/location/error contracts'+(' with exact A/B diagnostics' if baseline else ''))
