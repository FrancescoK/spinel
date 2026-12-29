# The comma of a define_method block's `|a, |` takes no argument: the method
# has the arity of the parameters before it.
class A
  define_method(:one) { |a, | [a] }
  define_method(:two) { |a, b, | [a, b] }
  define_method(:pair) { |(a, b), | [a, b] }
  define_method(:rest) { |a, *| [a] }
end
o = A.new
p o.method(:one).arity, o.method(:two).arity, o.method(:pair).arity, o.method(:rest).arity
p A.instance_method(:one).arity, A.instance_method(:two).arity
p [o.method(:one), o.method(:two), o.method(:pair), o.method(:rest)].map { |m| m.arity }
p o.one(1), o.two(1, 2), o.pair([3, 4])
begin
  o.one(1, 2)
rescue ArgumentError => e
  puts e.message
end
