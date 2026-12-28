# <<, >>, | and * of Integer redefined: on boxed values, in op-assigns and in folds named by a Symbol
class Integer
  def <<(o) = 1000 + o
  def >>(o) = 2000 + o
  def |(o) = 3000 - o
  def *(o) = 4000 - o
end
def l(a, b) = a << b
def r(a, b) = a >> b
p l(1, 2), l([1], 2), l(+"a", "b")
p r(8, 1)
p 1 << 2, 8 >> 1
x = 3
x <<= 1
p x
p [1, 2, 3].inject(:|)
p [1, 2, 3].inject(:*)
p [1, 2].reduce(5, :|)
p [1, 2].inject(&:|)
p [1, 2].inject { |a, b| a | b }
p [1.5, 2].inject(:*)
p (1..4).inject(:*)
p (1..4).reduce(2, :|)
p [[1], [2]].inject(:|)
op = :|
p [1, 2, 3].inject(op)
p({ a: 1, b: 2 }.values.inject(:*))
p [true, 1].map { |v| v }.inject(:|)
