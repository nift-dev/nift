fn[async](val(x)) { return x }
p := val(10)
a := [p]
o := {"k": p}
print(type(a[0]))
print(await a[0])
print(type(o.k))
print(await o.k)
o2 := {"a": [p, {"b": val(20)}]}
print(await o2.a[0])
print(await o2.a[1].b)
a.push(val(30))
print(await a[1])
