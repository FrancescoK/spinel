# method(:m) where only the run-time value tells which of the program's defs it is
class TrueClass
  def m(a, b = 1) = [:t, a]
  def one(a) = [a]
  def cmp(a, b) = b <=> a
end
class FalseClass; def m(a) = [:f, a]; end
class Integer; def m(a, *r) = [:i, a]; end
class Symbol; def m(a, k: 1) = [:y, a, k]; end
class NilClass; def m(a, b, c = 0) = [:n, a]; end
class String; def m(x) = [:s, x]; end
class Array; def m(x, y) = [:a, x]; end
class Hash; def m(x, y = 2, *z) = [:h, x]; end
class O; def m(q) = [:o, q]; end
def v(i) = [true, false, 5, :a, nil, "s", [1], { a: 1 }, O.new, 1.5][i]
9.times do |i|
  m = v(i).method(:m)
  p [m.arity, m.owner, m.name, m.parameters]
end
[0, 1, 2, 3, 5, 8].each { |i| p v(i).method(:m).call(9) }
p v(3).method(:m).call(9, k: 4)
3.times { |i| p [1].map(&v(i).method(:m)) }
begin
  v(9).method(:m)
rescue NameError => e
  puts e.message
end
# a true or false local
def b(n) = n > 1
[0, 2].each do |n|
  u = b(n)
  m = u.method(:m)
  p m.call(3), m.arity, m.owner
  p [4].map(&u.method(:m))
  begin
    p u.method(:one).call(1)
  rescue NameError => e
    puts e.message
  end
end
# in a block argument that holds a block of its own
def pk(i, m, &b) = i > 0 ? m : b
u = b(2)
p [1].map(&(u ? u.method(:one) : ->(x) { x }))
p [1, 2].sort(&(u ? u.method(:cmp) : proc { |x, y| x <=> y }))
2.times { |i| p [1].map(&pk(i, u.method(:one)) { |x| x }) }
p [true].map(&(u ? u.method(:&) : proc { |x| x }))
p [true, false].map(&u.method(:&)), [1].map(&u.method(:==))
