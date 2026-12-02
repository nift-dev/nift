fn[async](val(x)) { return x }
p := val(3)
print(type(true ? p : 0))
print(await (true ? p : 0))
discarded := p ?? val(9)
print(type(discarded))
print(await discarded)
