id := (n) => { return n }
fn[async](a(fs)) { for (args : fs) { sleep(1); args("from a") }; return 1 }
fn[async](b(fs)) { for (args : fs) { sleep(1); args("from b") }; return 2 }
x := a([id])
y := b([id])
print((await x) + (await y))
