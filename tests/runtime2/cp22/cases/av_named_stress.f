fn[async](work(x)) { return x + 1 }
g := work
total := 0
i := 0
while (i < 50) {
  p := g(i)
  total = total + await p
  i += 1
}
print(total)
