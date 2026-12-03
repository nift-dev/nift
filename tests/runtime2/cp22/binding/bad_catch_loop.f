fn[async](spin()) { i := 0; try { throw error("x") } catch (args) { while (i < 300) { args(1); i += 1 } }; return i }
print(await spin())
