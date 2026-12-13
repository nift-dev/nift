// Owner decision (2026-12-13): an uncertain assignment is checked by the
// binding type at run time, so this is an ordinary reached error (V4: legacy
// reports the same failure at the same statement).
x := 1
i := 0
while (i < 2) { x = x + 0.5; i += 1 }
