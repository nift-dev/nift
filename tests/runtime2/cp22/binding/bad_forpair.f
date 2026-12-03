id := (n) => { return n }
fn[async](spin(o)) { i := 0; for ((k, args) : o) { args(1); while (i < 300) { args(1); i += 1 } }; return i }
print(await spin({"a": id}))
