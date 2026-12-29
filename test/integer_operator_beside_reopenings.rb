# What stands behind Integer's own operators, or cannot reach them, leaves
# them alone; what stands ahead of them answers.
module Behind
  def +(o) = "behind"
end
class Integer
  include Comparable
  include Behind
end
def Integer.from(s) = s.to_i
class Money
  attr_reader :c
  def initialize(c) = @c = c
  def add(o) = Money.new(c + o.c)
  alias_method :+, :add
end

def sum(n)
  i = t = 0
  while i < n
    t = t + i * 3 % 7
    i += 1
  end
  t
end
p sum(100), Integer.from("12") + 1, (Money.new(2) + Money.new(3)).c, 5.clamp(1, 3)

# the operands of a program's own operator run in their written order
def pr(x) = (puts(x); x)
def g(*a) = a
module Ahead
  def *(o) = (puts "times"; super)
end
Float.prepend(Ahead)
a = 1.5
p g(pr(1), a * 2.0, pr(2))
