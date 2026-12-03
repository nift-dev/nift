fn[async](asq(x)) { return x * x }
o := {"in": {"f": asq}}
p := o.in.f(5)
print(await p)
