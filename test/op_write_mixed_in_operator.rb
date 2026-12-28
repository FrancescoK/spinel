# `v op= x` calls the operator as `v = v op x` does, whichever way the program
# gave the builtin class its own: a prepended module, an alias, define_method,
# class_eval, or a class body under another name of the class.
module Doubled
  def +(o) = super(o) * 2
end
class Integer
  prepend Doubled
end
x = 1
x += 5
p x
@y = 2
@y += 1
p @y
$g = 3
$g += 1
p $g
a = [1]
a[0] += 2
p a

class Float
  alias_method :minus, :-
  define_method(:-) { |o| minus(o).abs }
end
f = 1.5
f -= 4.0
p f

Text = String
class Text
  def %(o) = "#{self} of #{o}"
end
s = "one"
s %= 3
puts s

Integer.class_eval do
  def |(o) = [self, o]
end
b = 1
b |= 6
p b

# An operator of a class of the program's own leaves the builtin ones alone.
class Vec
  attr_reader :n
  def initialize(n) = @n = n
  def -(o) = Vec.new(@n - o)
  class ::Integer
    def ^(o) = 77
  end
end
v = Vec.new(9)
v -= 4
p v.n
n = 10
n -= 3
p n
n ^= 1
p n
