fn[async](val(x)) { return x }
a := []
o := {"k": val(0)}
i := 0
matched := 0
while (i < 50) {
  p := val(i)
  a.push(p)
  q := p ?? val(-1)
  if (p && q == p) { matched += 1 }
  i += 1
}
print(matched)
s := 0
for (x : a) { s += await x }
print(s)
print(a.length())
print(await o.k)
