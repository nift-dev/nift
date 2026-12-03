fn[async](inc(x)) { return x + 1 }
fn(getc()) { return inc }
g := getc()
p := g(41)
print(type(p))
print(await p)
