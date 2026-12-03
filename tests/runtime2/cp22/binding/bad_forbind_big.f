id := (n) => { return n }
fn[async](spin(fs)) { i := 0; for (args : fs) { args(1); while (i < 3000000) { args(1); i += 1 } }; return i }
print(await spin([id]))
