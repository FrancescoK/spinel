# The argument beside a block argument on a receiver of more than one class: a start, a count, an ifnone or a
# pattern is read as it is beside a written block.
def try = (yield rescue "#{$!.class}: #{$!.message}")
class Conv; def to_proc = proc { |x| x }; end
class Own; include Enumerable; def each = (yield 5; yield 6; self); end
class Bare; def each = (yield 7; self); end
none = proc { :none }
never = proc { false }
one = [1]
empty = []
[[3, 1, 2], 1..3, Own.new].each do |x|
  [:itself, proc { |v| v }, Conv.new].each do |t|
    p [x.class, x.sum(10, &t), x.sum(*one, &t), x.sum(*empty, &t)]
    p [x.count(1, &t), x.count(*one, &t), x.find_index(2, &t), x.find_index(6, &t)]
    p [x.any?(String, &t), x.all?(Integer, &t), x.none?(String, &t), x.one?(1, &t)]
    p [x.min_by(1, &t), x.max_by(2, &t), x.find(none, &t), x.find(nil, &t)]
    %i[sum count any?].each { |n| p [n, x.send(n, 1, &t), x.send(n, *one, &t)] }
  end
  p x.find(none, &never)
end
# a class with an each of its own beside the walk
[[3, 4], Own.new, 1..2].each do |x|
  [:itself, proc { |v| v }].each do |t|
    p [x.find(*empty, *empty, &t), x.map(*empty, *empty, &t), x.select(*empty, *empty, &t)]
  end
end
p Bare.new.each { |v| v }.class
