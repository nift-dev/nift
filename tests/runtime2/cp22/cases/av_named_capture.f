fn[async](add(a, b)) { return a + b }
fn(makec()) { return () => add(10, 5) }
f := makec()
p := f()
print(type(p))
print(await p)
