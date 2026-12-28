# A walk of a boxed value counts its arguments beside a builtin class the
# program gives a method of the name, and counts a `**` that holds a pair.
class String
  def each = yield(self)
end

def try
  p yield
rescue ArgumentError, NoMethodError => e
  p e.class
end

t = proc { |x| x }
[[3], (1..2)].each { |x| try { x.each(4, &t) } }
pairs = { a: 1 }
none = {}
[[3], (1..2), 5].each do |x|
  try { x.map(**pairs, &t) }
  try { x.map(**none, &t) }
end

# a walk that answers a value of its own, beside a splat and keywords
empty = []
[[3, 4], { 1 => 2 }].each do |x|
  p x.find(*empty, k: 1, &t)
  p x.find(*empty, &t), x.count(*empty, &t), x.map(*empty, &t)
  p x.min_by(*empty, 1, &t), x.partition(*empty, &t), x.any?(*empty, &t)
end
