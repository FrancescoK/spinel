# A builtin's block over the Enumerator of a program Enumerable's
# each_with_index takes the item and its index as one step.
class Items
  include Enumerable
  def each
    yield 7
    yield 8
    self
  end
end
def whole(r) = r.any? { |*x| return x }
def pair(r) = r.all? { |x, i| return [i, x] }
def one(r) = r.none? { |x| return x }
e = Items.new.each_with_index
[e, [[7, 0]], Items.new].each { |r| p whole(r), pair(r), one(r) }
p e.map { |*x| x }, e.map { |x| x }, e.select { |x, i| i > 0 }
