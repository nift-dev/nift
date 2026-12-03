id := (n) => { return n }
fn[async](a(fs)) { sleep(100); for (args : fs) { sleep(1); args("a") }; return 1 }
fn[async](b(fs)) { sleep(150); for (args : fs) { sleep(1); args("b") }; return 2 }
fn[async](c(fs)) { for (args : fs) { sleep(1); args("c") }; return 3 }
x := a([id])
y := b([id])
z := c([id])
print((await x) + (await y) + (await z))
