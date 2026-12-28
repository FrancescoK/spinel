# A computed send whose block argument no call gives a block: each call is the blockless one
def answer(r, name, b)
  v = r.send(name, &b)
  v
end
def listed(r, name, list, b)
  v = r.send(name, 1, *list, &b)
  v
end
def defaulted(r, name, x, b = nil) = r.send(name, x, &b)
[[3, 1], 1..3, { a: 1 }].each do |r|
  p answer(r, "first", nil)
  %w[any? all? none?].each { |name| p listed(r, name, [], nil) }
  %w[any? all? none? count].each { |name| p defaulted(r, name, 1), defaulted(r, name, [:a, 1]) }
end
[[3, 1], 1..3].each { |r| p defaulted(r, "sum", 1) }
