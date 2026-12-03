fn[async](add(a, b)) { return a + b }
g := add
print(type(g))
p := g(1, 2)
print(type(p))
print(await p)
