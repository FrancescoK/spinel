# A min or max of a run-time list with a block: the list may hold the count, on a value of any class
def least(r, list) = r.min(*list) { |a, b| b <=> a }
def named(r, list) = r.send(:min, *list) { |a, b| b <=> a }
def greatest(r, list, &b) = r.send(:max, *list, &b)
class Bag
  include Enumerable
  def initialize(*v) = @v = v
  def each(&b) = @v.each(&b)
end
[[3, 1, 2], { a: 3, b: 4 }, 1..3, Bag.new(5, 9, 7)].each do |r|
  [[], [1], [2]].each do |list|
    p least(r, list), named(r, list)
    p greatest(r, list) { |a, b| b <=> a }
  end
end
