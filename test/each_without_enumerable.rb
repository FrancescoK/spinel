# A class with an each and no Enumerable has none of its methods, and a splat of its instance is that instance.
class Only; def each = (yield 1; yield 2; self); end
class To; def to_a = [7, 8]; def each = yield(9); end
module Walks; include Enumerable; end
class Both; include Walks; def each = (yield 1; yield 2; self); end
class Sub < Both; end
class Ar < Array; end
S = Struct.new(:a, :b)
def try = p((yield rescue [$!.class, $!.message]))

a = Ar.new
a << 1
[Only.new, To.new, Both.new, Sub.new, a, S.new(1, 2), 1..2, 5].each do |v|
  p [*v].map { |z| z.class }
  p((v.to_a rescue $!.class))
end
[Only.new, Both.new, Sub.new, a, S.new(1, 2), 1..2, 5].each do |v|
  p((v.count(1) rescue $!.class))
  p((v.first(1) rescue $!.class))
end
x = Only.new
try { x.to_a }
try { x.min }
try { x.include?(1) }
try { x.each_slice(1).to_a }
try { x.inject { |m, y| m + y } }
