fn[async](val(x)) { return x }
fn(sumfs(xs)) { s := 0; for (x : xs) { s += await x }; return s }
total := 0
i := 0
while (i < 3) {
  a := [val(i), val(i + 10)]
  total += sumfs(a)
  i += 1
}
print(total)
