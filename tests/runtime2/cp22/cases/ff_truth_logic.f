fn[async](one()) { return 1 }
p := one()
if (p) { print("truthy") } else { print("falsy") }
print(!p)
print(p && "y")
print(p || "n")
n := 0
while (p && n < 3) { n += 1 }
print(n)
print(await p)
