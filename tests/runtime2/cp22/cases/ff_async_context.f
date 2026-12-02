fn[async](val(x)) { return x }
fn[async](sum2(a, b)) { return (await a) + (await b) }
p := val(4)
q := val(5)
r := sum2(p, q)
print(await r)
fn[async](nested(xs)) { return (await xs[0]) + (await xs[1]) }
s := nested([val(6), val(7)])
print(await s)
