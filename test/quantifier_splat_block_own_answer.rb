# A quantifier with a run-time list and a block: a class of the program that answers the call gets both, however it
# answers, by method_missing, by an alias or by a reopened builtin's method
class Missing
  def method_missing(name, *a) = [name, a, block_given? ? yield(4) : :none]
  def respond_to_missing?(*) = true
end
class Base
  def one?(*a) = [:own, a, block_given?]
end
class Aliased < Base
  alias any? one?
end
class Set
  def all?(*a) = [:set, a, block_given?]
end
def any(r, list) = r.any?(*list) { |x| x }
def none(r, list) = r.none?(*list) { |x| x }
def all(r, list, &b) = r.all?(*list, &b)
[Missing.new, Aliased.new, [], [1]].each { |r| [[], [1]].each { |list| p any(r, list) } }
[Missing.new, [], [1]].each { |r| [[], [1]].each { |list| p none(r, list) } }
[Missing.new, Set[1], [2]].each { |r| [[], [1]].each { |list| p all(r, list) { |x| x } } }
p any(Missing.new, [1, 2])
