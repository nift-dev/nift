fn[async](val(x)) { return x }
fn(pick(c, a)) { if (c) { return a }; return bytes([65, 66]) }
p := val(1)
x := pick(true, p)
x
print(type(x))
print("after")
print(await x)
