fn[async](val(x)) { return x }
fn(ident(x)) { return x }
fn(consume(x)) { return await x }
p := val(7)
q := ident(p)
print(q == p)
print(consume(q))
print(consume(q))
print(p.done())
print(p.status())
