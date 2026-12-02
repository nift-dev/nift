fn[async](val(x)) { return x }
fn(pick(c, a)) { if (c) { return a }; return {"k": 1} }
p := val(1)
x := pick(true, p)
x
print(type(x))
print("after")
print(await x)
