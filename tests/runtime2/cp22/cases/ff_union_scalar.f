fn[async](val(x)) { return x }
fn(pick(c, a)) { if (c) { return a }; return 7 }
p := val(1)
a := pick(false, p)
a
b := pick(true, p)
b
print(type(a))
print(type(b))
print(await b)
print("after")
