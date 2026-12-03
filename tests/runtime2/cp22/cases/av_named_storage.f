fn[async](asq(x)) { return x * x }
a := [asq]
o := {"k": asq}
print(await o.k(6))
h := a[0]
print(await h(7))
