fn[async](mul(a, b)) { return a * b }
fn(apply(g, x, y)) { return g(x, y) }
p := apply(mul, 6, 7)
print(type(p))
print(await p)
