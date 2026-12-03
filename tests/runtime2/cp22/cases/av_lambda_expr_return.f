fn[async](work(x)) { return x + 7 }
f := () => work(5)
p := f()
print(type(p))
print(await p)
