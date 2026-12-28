# A block given to define_method counts its arguments as a method does: a
# trailing comma and a destructured parameter take one argument each
def t
  yield
rescue ArgumentError
  :refused
end

class A
  define_method(:initialize) { |a, | @a = a }
  attr_reader :a
end

class B
  define_method(:one) { |a, | a }
  define_method(:pair) { |(a, b)| [a, b] }
  define_method(:both) { |(a, b), c| [a, b, c] }
end

[A].each do |c|
  p t { c.new(1).a }
  p t { c.new(1, k: 2).a }
end
o = B.new
two = [1, 2]
p t { o.one(1) }, t { o.one([1, 2]) }, t { o.one(*two) }
p t { o.pair([1, 2]) }, t { o.pair(*two) }
p t { o.both([1, 2], 3) }, t { o.both(*two) }, t { o.both(*two, 3) }
