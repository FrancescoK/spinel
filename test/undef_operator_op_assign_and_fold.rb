# An operator an undef takes from Integer, in op-assigns and folds
class Integer
  undef_method :+
  undef_method :|
end
def try
  p yield
rescue NoMethodError => e
  puts e.message
end
def f(x, y)
  x += y
  x
end
try { f(1, 2) }
try { f(1.5, 2) }
try { x = 1; x += 1; x }
try { [1, 2].inject(:+) }
try { [1, 2].inject(:|) }
try { [1, 2].inject { |a, b| a + b } }
h = { a: 1 }
try { h[:a] += 1; h }
