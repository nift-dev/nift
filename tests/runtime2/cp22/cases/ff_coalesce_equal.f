fn[async](val(x)) { return x }
p := val(1)
q := p
r := val(1)
print(p == q)
print(p != q)
print(p == r)
print(p != r)
print(p == 1)
print(p != 1)
x := p ?? 0
y := null ?? p
print(type(x))
print(await x)
print(await y)
