fn[async](asq(x)) { return x * x }
o := {"f": asq}
p := o.f(3)
print(type(p))
print(await p)
g := o.f
print(await g(4))
