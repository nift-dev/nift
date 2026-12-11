fn add(a, b) { return a + b }
fn(fact(n)) { if(n < 2) { return 1 } return n * fact(n - 1) }
fn[async] triple(x) { return x * 3 }
fn(make(n)) { return (x) => add(x, n) }
g := add
f := make(10)
print(add(2, 3))
print(fact(5))
print(g(4, 5))
print(f(7))
print(await triple(3))
