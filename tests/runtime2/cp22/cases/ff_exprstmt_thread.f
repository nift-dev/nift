fn(w()) { return 1 }
t := thread(w)
t
print("after")
print(t.join())
